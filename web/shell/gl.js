/*
 * WebGL2 backend: draws the batches the host builds each frame (r_EndFrame
 * in web/host/sg_render.c) with SimpleGraphic's shaders and GL state
 * (assets/gles/tinted_texture.*, r_main.cpp, r_texture.cpp).
 *
 * Textures are 2D array textures, as in SimpleGraphic. Uploads of large
 * images are split into bands and spread over frames (about uploadTime ms
 * per frame), so loading the passive tree never causes a long frame.
 */

const VERTEX_BYTES = 36;

// Pixel formats (web/host/codec.h)
const PIXFMT_RGB8 = 1, PIXFMT_RGBA8 = 2, PIXFMT_BC1 = 3, PIXFMT_BC2 = 4, PIXFMT_BC3 = 5, PIXFMT_BC7 = 6;
// Texture flags
const TF_CLAMP = 1, TF_NEAREST = 4;

const VERT_SRC = `#version 300 es
uniform vec2 u_screenSize;
in vec2 a_vertex;
in vec2 a_texcoord;
in vec4 a_tint;
in vec2 a_texId;
out vec2 v_texcoord;
out vec4 v_tint;
out vec2 v_texId;
vec2 SceneToNdc(vec2 scenePos) {
	vec2 unitPos = scenePos / u_screenSize;
	return mix(vec2(-1.0, 1.0), vec2(1.0, -1.0), unitPos);
}
void main(void) {
	v_texcoord = a_texcoord;
	v_tint = a_tint;
	v_texId = a_texId;
	gl_Position = vec4(SceneToNdc(a_vertex), 0, 1);
}`;

function fragSource(count) {
	let sw = '';
	for (let i = 0; i < count; i++) {
		if (i === 0) {
			sw += `if (v_texId.x < ${i}.5) `;
		} else if (i === count - 1) {
			sw += 'else ';
		} else {
			sw += `else if (v_texId.x < ${i}.5) `;
		}
		sw += `{ color = texture(s_tex[${i}], vec3(v_texcoord, v_texId.y)); }\n`;
	}
	return `#version 300 es
precision mediump float;
uniform highp sampler2DArray s_tex[${count}];
in vec2 v_texcoord;
in vec4 v_tint;
in vec2 v_texId;
out vec4 f_fragColor;
void main(void) {
	vec4 color;
	${sw}
	f_fragColor = color * v_tint;
}`;
}

export class Renderer {
	constructor(canvas, onContextRestored) {
		this.canvas = canvas;
		this.uploadChunk = 2 << 20;    // bytes per upload call at most
		this.uploadTime = 4;           // ms of uploads per frame
		this.uploadMax = 64 << 20;     // bytes per frame at most
		this.textures = new Map();     // id -> { tex, pending upload or null }
		this.uploadQueue = [];         // textures with pending uploads, in order
		this.onContextRestored = onContextRestored;
		this.lost = false;
		canvas.addEventListener('webglcontextlost', (e) => {
			e.preventDefault();
			console.warn('WebGL context lost: textures will be uploaded again when it is restored');
			this.lost = true;
		});
		canvas.addEventListener('webglcontextrestored', () => {
			console.warn('WebGL context restored');
			this.lost = false;
			this.init();
			if (this.onContextRestored) {
				this.onContextRestored();
			}
		});
		this.init();
	}

	init() {
		const gl = this.canvas.getContext('webgl2', {
			alpha: false,
			antialias: false,
			depth: false,
			stencil: false,
			premultipliedAlpha: false,
			preserveDrawingBuffer: false,
			powerPreference: 'high-performance',
			desynchronized: true,
		});
		if (!gl) {
			throw new Error('WebGL 2 is not available');
		}
		this.gl = gl;
		this.extBPTC = gl.getExtension('EXT_texture_compression_bptc');
		this.extS3TC = gl.getExtension('WEBGL_compressed_texture_s3tc');
		this.extS3TCsRGB = gl.getExtension('WEBGL_compressed_texture_s3tc_srgb');
		this.extAniso = gl.getExtension('EXT_texture_filter_anisotropic');
		this.maxAniso = this.extAniso ? Math.min(16, gl.getParameter(this.extAniso.MAX_TEXTURE_MAX_ANISOTROPY_EXT)) : 0;
		this.maxTexSize = gl.getParameter(gl.MAX_TEXTURE_SIZE);
		this.maxTexUnits = Math.min(16, gl.getParameter(gl.MAX_TEXTURE_IMAGE_UNITS));

		const prog = this.program(VERT_SRC, fragSource(this.maxTexUnits));
		this.prog = prog;
		this.uScreenSize = gl.getUniformLocation(prog, 'u_screenSize');
		gl.useProgram(prog);
		for (let i = 0; i < this.maxTexUnits; i++) {
			gl.uniform1i(gl.getUniformLocation(prog, `s_tex[${i}]`), i);
		}

		this.vao = gl.createVertexArray();
		gl.bindVertexArray(this.vao);
		this.vbo = gl.createBuffer();
		this.vboSize = 0;
		gl.bindBuffer(gl.ARRAY_BUFFER, this.vbo);
		const attr = (name, size, type, offset) => {
			const loc = gl.getAttribLocation(prog, name);
			gl.enableVertexAttribArray(loc);
			gl.vertexAttribPointer(loc, size, type, false, VERTEX_BYTES, offset);
		};
		attr('a_vertex', 2, gl.FLOAT, 0);
		attr('a_texcoord', 2, gl.FLOAT, 8);
		attr('a_tint', 4, gl.FLOAT, 16);
		attr('a_texId', 2, gl.UNSIGNED_SHORT, 32);
		this.ibo = gl.createBuffer();
		this.iboQuads = 0;
		this.ensureIndices(16384);

		gl.enable(gl.BLEND);
		gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
		gl.enable(gl.SCISSOR_TEST);
		gl.disable(gl.DEPTH_TEST);
		gl.disable(gl.CULL_FACE);
		gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);

		// Bound in place of textures whose pixels have not arrived yet
		this.emptyTex = gl.createTexture();
		gl.bindTexture(gl.TEXTURE_2D_ARRAY, this.emptyTex);
		gl.texStorage3D(gl.TEXTURE_2D_ARRAY, 1, gl.RGBA8, 1, 1, 1);
		gl.texSubImage3D(gl.TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(4));
		gl.texParameteri(gl.TEXTURE_2D_ARRAY, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
		gl.texParameteri(gl.TEXTURE_2D_ARRAY, gl.TEXTURE_MAG_FILTER, gl.NEAREST);

		// Textures do not survive a lost context: small images decoded by
		// the host are kept and uploaded again, the others are loaded again
		this.uploadQueue = [];
		for (const t of this.textures.values()) {
			t.glTex = null;
			t.done = false;
			if (t.source) {
				this.queueUpload(t, t.source);
			} else if (t.reloadPath && this.onReload) {
				this.onReload(t.id, t.reloadPath, t.flags);
			}
		}
	}

	program(vsrc, fsrc) {
		const gl = this.gl;
		const compile = (type, src) => {
			const s = gl.createShader(type);
			gl.shaderSource(s, src);
			gl.compileShader(s);
			if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) {
				throw new Error(`Shader compile failure: ${gl.getShaderInfoLog(s)}`);
			}
			return s;
		};
		const p = gl.createProgram();
		gl.attachShader(p, compile(gl.VERTEX_SHADER, vsrc));
		gl.attachShader(p, compile(gl.FRAGMENT_SHADER, fsrc));
		gl.linkProgram(p);
		if (!gl.getProgramParameter(p, gl.LINK_STATUS)) {
			throw new Error(`Program link failure: ${gl.getProgramInfoLog(p)}`);
		}
		return p;
	}

	ensureIndices(quads) {
		if (quads <= this.iboQuads) {
			return;
		}
		let n = Math.max(this.iboQuads, 16384);
		while (n < quads) {
			n *= 2;
		}
		const idx = new Uint32Array(n * 6);
		// 3-2
		// |/|
		// 0-1
		for (let q = 0, v = 0, i = 0; q < n; q++, v += 4) {
			idx[i++] = v; idx[i++] = v + 1; idx[i++] = v + 2;
			idx[i++] = v; idx[i++] = v + 2; idx[i++] = v + 3;
		}
		const gl = this.gl;
		gl.bindVertexArray(this.vao);
		gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, this.ibo);
		gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, idx, gl.STATIC_DRAW);
		this.iboQuads = n;
	}

	resize(width, height) {
		if (this.canvas.width !== width || this.canvas.height !== height) {
			this.canvas.width = width;
			this.canvas.height = height;
		}
	}

	// ---------- Textures ----------

	glFormat(format, srgb) {
		const gl = this.gl;
		switch (format) {
		case PIXFMT_RGB8:
			return { internal: srgb ? gl.SRGB8 : gl.RGB8, format: gl.RGB, type: gl.UNSIGNED_BYTE, block: 0, bpp: 3 };
		case PIXFMT_RGBA8:
			return { internal: srgb ? gl.SRGB8_ALPHA8 : gl.RGBA8, format: gl.RGBA, type: gl.UNSIGNED_BYTE, block: 0, bpp: 4 };
		case PIXFMT_BC1:
			return { internal: srgb ? this.extS3TCsRGB.COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT : this.extS3TC.COMPRESSED_RGBA_S3TC_DXT1_EXT, block: 8 };
		case PIXFMT_BC2:
			return { internal: srgb ? this.extS3TCsRGB.COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT : this.extS3TC.COMPRESSED_RGBA_S3TC_DXT3_EXT, block: 16 };
		case PIXFMT_BC3:
			return { internal: srgb ? this.extS3TCsRGB.COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT : this.extS3TC.COMPRESSED_RGBA_S3TC_DXT5_EXT, block: 16 };
		case PIXFMT_BC7:
			return { internal: srgb ? this.extBPTC.COMPRESSED_SRGB_ALPHA_BPTC_UNORM_EXT : this.extBPTC.COMPRESSED_RGBA_BPTC_UNORM_EXT, block: 16 };
		default:
			throw new Error(`unknown pixel format ${format}`);
		}
	}

	get supportsBC7() {
		return !!this.extBPTC;
	}

	get supportsS3TC() {
		return !!this.extS3TC;
	}

	/*
	 * Queues an image for upload. source: { format, srgb, width, height,
	 * layers, levels, data (Uint8Array, layer-major then level), levelSizes }
	 * The texture draws as transparent until its upload completes; onDone
	 * is called then.
	 */
	upload(id, flags, source, onDone, reloadPath) {
		let t = this.textures.get(id);
		if (t) {
			this.deleteGL(t);
		} else {
			t = { id };
			this.textures.set(id, t);
		}
		t.flags = flags;
		t.source = source;
		t.onDone = onDone;
		t.reloadPath = reloadPath || null;
		t.keepSource = !reloadPath;
		this.queueUpload(t, source);
	}

	/* Uploads at once (small images decoded synchronously by the host) */
	uploadNow(id, flags, source) {
		this.upload(id, flags, source, null);
		const t = this.textures.get(id);
		while (t.pending) {
			this.uploadStep(t, Infinity);
		}
		this.uploadQueue = this.uploadQueue.filter((q) => q !== t);
	}

	queueUpload(t, source) {
		t.pending = { layer: 0, level: 0, row: 0, offset: 0 };
		t.done = false;
		if (!this.uploadQueue.includes(t)) {
			this.uploadQueue.push(t);
		}
	}

	allocate(t) {
		const gl = this.gl;
		const s = t.source;
		const f = this.glFormat(s.format, s.srgb);
		t.fmt = f;
		const tex = gl.createTexture();
		gl.bindTexture(gl.TEXTURE_2D_ARRAY, tex);
		gl.texParameteri(gl.TEXTURE_2D_ARRAY, gl.TEXTURE_BASE_LEVEL, 0);
		gl.texParameteri(gl.TEXTURE_2D_ARRAY, gl.TEXTURE_MAX_LEVEL, s.levels - 1);
		gl.texParameteri(gl.TEXTURE_2D_ARRAY, gl.TEXTURE_MIN_FILTER, s.levels === 1 ? gl.LINEAR : gl.LINEAR_MIPMAP_LINEAR);
		gl.texParameteri(gl.TEXTURE_2D_ARRAY, gl.TEXTURE_MAG_FILTER, (t.flags & TF_NEAREST) ? gl.NEAREST : gl.LINEAR);
		if (this.extAniso) {
			gl.texParameterf(gl.TEXTURE_2D_ARRAY, this.extAniso.TEXTURE_MAX_ANISOTROPY_EXT, this.maxAniso);
		}
		const wrap = (t.flags & TF_CLAMP) ? gl.CLAMP_TO_EDGE : gl.REPEAT;
		gl.texParameteri(gl.TEXTURE_2D_ARRAY, gl.TEXTURE_WRAP_S, wrap);
		gl.texParameteri(gl.TEXTURE_2D_ARRAY, gl.TEXTURE_WRAP_T, wrap);
		gl.texStorage3D(gl.TEXTURE_2D_ARRAY, s.levels, f.internal, s.width, s.height, s.layers);
		t.glTex = tex;
	}

	/* Uploads up to budget bytes of a pending texture; returns bytes used */
	uploadStep(t, budget) {
		const gl = this.gl;
		const s = t.source;
		const p = t.pending;
		if (!t.glTex) {
			this.allocate(t);
		}
		gl.bindTexture(gl.TEXTURE_2D_ARRAY, t.glTex);
		let used = 0;
		const f = t.fmt;
		while (p.layer < s.layers && used < budget) {
			const w = Math.max(1, s.width >> p.level);
			const h = Math.max(1, s.height >> p.level);
			const levelBytes = s.levelSizes[p.level];
			// Start a level that would not fit what is left with a fresh
			// budget, so it goes up in one call: a partial upload makes the
			// browser clear the level first
			if (p.row === 0 && levelBytes > budget - used &&
				(used > 0 || (budget < this.uploadChunk && levelBytes <= this.uploadChunk))) {
				break;
			}
			if (f.block) {
				// Bands of whole block rows
				const bw = Math.max(1, (w + 3) >> 2);
				const bh = Math.max(1, (h + 3) >> 2);
				const rowBytes = bw * f.block;
				const rowsLeft = bh - p.row;
				const rows = Math.max(1, Math.min(rowsLeft, Math.floor((budget - used) / rowBytes)));
				const start = p.offset + p.row * rowBytes;
				const y = p.row * 4;
				const bandH = Math.min(h - y, rows * 4);
				gl.compressedTexSubImage3D(gl.TEXTURE_2D_ARRAY, p.level, 0, y, p.layer, w, bandH, 1, f.internal,
					s.data.subarray(start, start + rows * rowBytes));
				used += rows * rowBytes;
				p.row += rows;
				if (p.row < bh) {
					continue;
				}
			} else {
				const rowBytes = w * f.bpp;
				const rowsLeft = h - p.row;
				const rows = Math.max(1, Math.min(rowsLeft, Math.floor((budget - used) / rowBytes)));
				const start = p.offset + p.row * rowBytes;
				gl.texSubImage3D(gl.TEXTURE_2D_ARRAY, p.level, 0, p.row, p.layer, w, rows, 1, f.format, f.type,
					s.data.subarray(start, start + rows * rowBytes));
				used += rows * rowBytes;
				p.row += rows;
				if (p.row < h) {
					continue;
				}
			}
			// Next level, then next layer
			p.row = 0;
			p.offset += levelBytes;
			p.level++;
			if (p.level === s.levels) {
				p.level = 0;
				p.layer++;
			}
		}
		if (p.layer >= s.layers) {
			t.pending = null;
			t.done = true;
			// Keep the pixels only while a lost context could need them again
			t.source = t.keepSource ? s : null;
			if (t.onDone) {
				const cb = t.onDone;
				t.onDone = null;
				cb();
			}
		}
		return used;
	}

	/* Spends this frame's upload budget */
	processUploads() {
		if (this.lost) {
			return;
		}
		// As much as fits in uploadTime (at least one chunk): a fast machine
		// takes in a whole screen of images in a few frames
		const start = performance.now();
		let total = 0;
		while (this.uploadQueue.length && total < this.uploadMax) {
			const t = this.uploadQueue[0];
			if (!t.pending) {
				this.uploadQueue.shift();
				continue;
			}
			if (total > 0 && performance.now() - start >= this.uploadTime) {
				break;
			}
			const used = this.uploadStep(t, Math.min(this.uploadChunk, this.uploadMax - total));
			total += used;
			if (!t.pending) {
				this.uploadQueue.shift();
			} else if (used === 0) {
				// Waiting for next frame's full budget
				break;
			}
		}
	}

	/* Moves a texture to the front of the upload queue */
	prioritize(id) {
		const t = this.textures.get(id);
		if (t && t.pending) {
			const i = this.uploadQueue.indexOf(t);
			if (i > 0) {
				this.uploadQueue.splice(i, 1);
				this.uploadQueue.unshift(t);
			}
		}
	}

	deleteGL(t) {
		if (t.glTex) {
			this.gl.deleteTexture(t.glTex);
			t.glTex = null;
		}
		t.pending = null;
		t.done = false;
		const i = this.uploadQueue.indexOf(t);
		if (i >= 0) {
			this.uploadQueue.splice(i, 1);
		}
	}

	free(id) {
		const t = this.textures.get(id);
		if (t) {
			this.deleteGL(t);
			t.source = null;
			t.onDone = null;
			this.textures.delete(id);
		}
	}

	// ---------- Frames ----------

	/*
	 * Draws a frame. batches: Int32Array view, stride 7 + maxTexUnits; vertices:
	 * Uint8Array view of numQuads * 4 vertices; clear: [r, g, b, a].
	 */
	render(batches, numBatches, stride, vertices, numQuads, clear, screenW, screenH) {
		if (this.lost) {
			return;
		}
		const gl = this.gl;
		gl.viewport(0, 0, this.canvas.width, this.canvas.height);
		gl.disable(gl.SCISSOR_TEST);
		gl.clearColor(clear[0], clear[1], clear[2], clear[3]);
		gl.clear(gl.COLOR_BUFFER_BIT);
		gl.enable(gl.SCISSOR_TEST);
		if (!numBatches) {
			return;
		}
		gl.useProgram(this.prog);
		gl.bindVertexArray(this.vao);
		gl.bindBuffer(gl.ARRAY_BUFFER, this.vbo);
		const bytes = numQuads * 4 * VERTEX_BYTES;
		if (bytes > this.vboSize) {
			this.vboSize = Math.max(bytes, this.vboSize * 2, 1 << 20);
			gl.bufferData(gl.ARRAY_BUFFER, this.vboSize, gl.DYNAMIC_DRAW);
		}
		gl.bufferSubData(gl.ARRAY_BUFFER, 0, vertices, 0, bytes);
		this.ensureIndices(numQuads);
		gl.uniform2f(this.uScreenSize, screenW, screenH);
		gl.viewport(0, 0, screenW, screenH);
		const units = this.maxTexUnits;
		const bound = this.boundTex || (this.boundTex = new Array(units).fill(null));
		bound.fill(undefined);
		// Set when a texture drew as transparent because its pixels are not
		// on the GPU yet (still uploading, or uploading again after a lost
		// context): the frame must then be drawn again even if the program
		// draws the same thing, see worker.js frame()
		this.drewPending = false;
		for (let b = 0; b < numBatches; b++) {
			const o = b * stride;
			gl.scissor(batches[o], batches[o + 1], batches[o + 2], batches[o + 3]);
			const numTex = batches[o + 4];
			for (let i = 0; i < numTex; i++) {
				const id = batches[o + 5 + i];
				const t = this.textures.get(id);
				const glTex = t && t.done ? t.glTex : this.emptyTex;
				if (glTex === this.emptyTex && id) {
					this.drewPending = true;
				}
				if (bound[i] !== glTex) {
					gl.activeTexture(gl.TEXTURE0 + i);
					gl.bindTexture(gl.TEXTURE_2D_ARRAY, glTex);
					bound[i] = glTex;
				}
			}
			for (let i = numTex; i < units; i++) {
				if (bound[i] !== this.emptyTex) {
					gl.activeTexture(gl.TEXTURE0 + i);
					gl.bindTexture(gl.TEXTURE_2D_ARRAY, this.emptyTex);
					bound[i] = this.emptyTex;
				}
			}
			const first = batches[o + 5 + units];
			const count = batches[o + 6 + units];
			gl.drawElements(gl.TRIANGLES, count * 6, gl.UNSIGNED_INT, first * 6 * 4);
		}
		gl.activeTexture(gl.TEXTURE0);
	}
}
