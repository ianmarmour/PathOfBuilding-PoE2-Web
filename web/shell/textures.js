/*
 * Background texture loading (r_texture.cpp's texture manager): a queue of
 * images ordered by loading priority, fetched and decoded by a pool of
 * decode workers (decoder.js), then handed to the renderer, which uploads
 * them within its per-frame budget.
 *
 * Images can also be prefetched: at startup, those the program asked for
 * first in the previous session are fetched and decoded while the program
 * starts, and handed over when it asks for them.
 */

const TEX_SIZE_KNOWN = 3, TEX_DONE = 5;

/* Requests each decode worker downloads at once (it decodes one at a time) */
const PER_WORKER = 8;

export class TextureLoader {
	/*
	 * opts: { renderer, workers, source(path) -> { urls } | { bytes } | null,
	 *         onEvent(id, status, width, height, layers, error) }
	 */
	constructor(opts) {
		this.renderer = opts.renderer;
		this.source = opts.source;
		this.onEvent = opts.onEvent;
		this.queue = [];               // waiting: { id, path, flags, pri, seq }
		this.inFlight = new Map();     // id -> request (prefetches: 'pre:' + key)
		this.prefetched = new Map();   // key -> prefetch { key, url, req, result, sent }
		this.seq = 0;
		this.recorded = null;          // [path, flags] of the images asked for, while recording
		this.workers = [];
		for (let i = 0; i < opts.workers; i++) {
			const w = new Worker(new URL('decoder.js', import.meta.url), { type: 'module', name: `decoder ${i}` });
			w.busy = 0;
			w.onmessage = (e) => this.onDecoded(w, e.data);
			this.workers.push(w);
		}
	}

	/* Fetches and decodes an image the program is expected to ask for */
	prefetch(path, flags, urls) {
		const key = `${flags}|${path}`;
		if (this.prefetched.has(key)) {
			return;
		}
		const pre = { key, urls: urls.join(' '), req: null, result: null };
		this.prefetched.set(key, pre);
		// Sent at once, past the limit on requests per worker: the workers
		// download them while the program starts
		const worker = this.workers[this.seq++ % this.workers.length];
		this.send(worker, { id: `pre:${key}`, path, flags, pre }, { urls });
	}

	/* Forgets prefetched images that the program has not asked for */
	dropPrefetched() {
		for (const [key, pre] of this.prefetched) {
			if (!pre.req) {
				this.prefetched.delete(key);
			}
		}
	}

	/* Records the images asked for from now on (see takeRecord) */
	record() {
		this.recorded = [];
	}

	takeRecord() {
		const r = this.recorded;
		this.recorded = null;
		return r;
	}

	load(id, path, flags, pri) {
		this.cancel(id);
		const key = `${flags}|${path}`;
		if (this.recorded && this.recorded.length < 1000) {
			this.recorded.push([path, flags]);
		}
		const pre = this.prefetched.get(key);
		if (pre) {
			this.prefetched.delete(key);
			const src = this.source(path);
			if (src && src.urls && src.urls.join(' ') === pre.urls && !(pre.result && pre.result.error)) {
				// Already fetched or on its way: handed over when decoded
				const req = { id, path, flags, pri };
				this.inFlight.set(id, req);
				if (pre.result) {
					const res = pre.result;
					// Not from within the program's call: as if just decoded
					queueMicrotask(() => {
						if (this.inFlight.get(id) === req) {
							this.inFlight.delete(id);
							this.deliver(req, res);
						}
					});
				} else {
					pre.req = req;
				}
				return;
			}
		}
		this.queue.push({ id, path, flags, pri, seq: this.seq++ });
		this.sort();
		this.pump();
	}

	setPriority(id, pri) {
		const req = this.queue.find((r) => r.id === id);
		if (req) {
			req.pri = pri;
			this.sort();
		}
		this.renderer.prioritize(id);
	}

	cancel(id) {
		const i = this.queue.findIndex((r) => r.id === id);
		if (i >= 0) {
			this.queue.splice(i, 1);
		}
		const req = this.inFlight.get(id);
		if (req) {
			req.cancelled = true;
		}
	}

	sort() {
		// Highest priority first, then in the order of the requests
		this.queue.sort((a, b) => (b.pri - a.pri) || (a.seq - b.seq));
	}

	get pending() {
		let n = this.queue.length + this.inFlight.size;
		for (const r of this.inFlight.values()) {
			n -= r.pre ? 1 : 0;
		}
		return n;
	}

	pump() {
		while (this.queue.length) {
			let worker = null;
			for (const w of this.workers) {
				if (w.busy < PER_WORKER && (!worker || w.busy < worker.busy)) {
					worker = w;
				}
			}
			if (!worker) {
				return;
			}
			const req = this.queue.shift();
			const src = this.source(req.path);
			if (!src) {
				this.onEvent(req.id, TEX_DONE, 0, 0, 0, 1);
				continue;
			}
			this.send(worker, req, src);
		}
	}

	send(worker, req, src) {
		// Prefetches are not counted: they do not hold back the program's requests
		if (!req.pre) {
			worker.busy++;
		}
		this.inFlight.set(req.id, req);
		const r = this.renderer;
		const msg = {
			id: req.id,
			name: req.path,
			flags: req.flags,
			maxDim: r.maxTexSize,
			bc7: r.supportsBC7,
			s3tc: r.supportsS3TC,
		};
		if (src.bytes) {
			msg.bytes = src.bytes;
			worker.postMessage(msg, [src.bytes.buffer]);
		} else {
			msg.urls = src.urls;
			worker.postMessage(msg);
		}
	}

	onDecoded(worker, res) {
		const req = this.inFlight.get(res.id);
		if (typeof res.id === 'number') {
			worker.busy--;
		}
		this.inFlight.delete(res.id);
		if (req && req.pre) {
			// A prefetch: for the program's request it became, or kept
			const pre = req.pre;
			const load = pre.req;
			if (load) {
				if (this.inFlight.get(load.id) === load && !load.cancelled) {
					this.inFlight.delete(load.id);
					this.deliver(load, res);
				}
			} else if (this.prefetched.get(pre.key) === pre) {
				pre.result = res;
			}
		} else if (req && !req.cancelled) {
			this.deliver(req, res);
		}
		this.pump();
	}

	deliver(req, res) {
		if (res.error) {
			console.warn(`'${req.path}': ${res.error}`);
			this.onEvent(req.id, TEX_DONE, 0, 0, 0, 1);
			return;
		}
		this.onEvent(req.id, TEX_SIZE_KNOWN, res.width, res.height, res.layers, 0);
		const source = {
			format: res.format,
			srgb: res.srgb,
			width: res.width,
			height: res.height,
			layers: res.layers,
			levels: res.levels,
			levelSizes: res.levelSizes,
			data: new Uint8Array(res.data),
		};
		this.renderer.upload(req.id, req.flags, source, () => {
			this.onEvent(req.id, TEX_DONE, res.width, res.height, res.layers, 0);
		}, req.path);
	}
}
