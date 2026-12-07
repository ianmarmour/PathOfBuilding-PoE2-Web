/*
 * Background texture loading (r_texture.cpp's texture manager): a queue of
 * images ordered by loading priority, decoded by a pool of decode workers
 * (decoder.js), then handed to the renderer, which uploads them within its
 * per-frame budget.
 */

const TEX_SIZE_KNOWN = 3, TEX_DONE = 5;

export class TextureLoader {
	/*
	 * opts: { renderer, workers, source(path) -> { url } | { bytes } | null,
	 *         onEvent(id, status, width, height, layers, error) }
	 */
	constructor(opts) {
		this.renderer = opts.renderer;
		this.source = opts.source;
		this.onEvent = opts.onEvent;
		this.queue = [];               // waiting: { id, path, flags, pri, seq }
		this.inFlight = new Map();     // id -> request
		this.seq = 0;
		this.workers = [];
		for (let i = 0; i < opts.workers; i++) {
			const w = new Worker(new URL('decoder.js', import.meta.url), { type: 'module', name: `decoder ${i}` });
			w.busy = 0;
			w.onmessage = (e) => this.onDecoded(w, e.data);
			this.workers.push(w);
		}
	}

	load(id, path, flags, pri) {
		this.cancel(id);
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
		return this.queue.length + this.inFlight.size;
	}

	pump() {
		while (this.queue.length) {
			// At most two requests per worker, so a fetch overlaps a decode
			let worker = null;
			for (const w of this.workers) {
				if (w.busy < 2 && (!worker || w.busy < worker.busy)) {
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
			worker.busy++;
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
				msg.url = src.url;
				worker.postMessage(msg);
			}
		}
	}

	onDecoded(worker, res) {
		worker.busy--;
		const req = this.inFlight.get(res.id);
		this.inFlight.delete(res.id);
		if (req && !req.cancelled) {
			if (res.error) {
				console.warn(`'${req.path}': ${res.error}`);
				this.onEvent(res.id, TEX_DONE, 0, 0, 0, 1);
			} else {
				this.onEvent(res.id, TEX_SIZE_KNOWN, res.width, res.height, res.layers, 0);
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
				this.renderer.upload(res.id, req.flags, source, () => {
					this.onEvent(res.id, TEX_DONE, res.width, res.height, res.layers, 0);
				}, req.path);
			}
		}
		this.pump();
	}
}
