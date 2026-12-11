/*
** Image decoding (see codec.h). Mirrors SimpleGraphic's core_image.cpp and
** the texture preparation in r_texture.cpp.
*/
#include "codec.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb_image_resize.h"

#define BCDEC_IMPLEMENTATION
#include "bcdec.h"

#include "zstd.h"

#include "src/webp/decode.h"

static int failed(const char** err, const char* msg)
{
	if (err) *err = msg;
	return 1;
}

static int isBlockFormat(int format)
{
	return format >= PIXFMT_BC1 && format <= PIXFMT_BC7;
}

size_t codec_level_size(int format, int width, int height)
{
	if (width < 1) width = 1;
	if (height < 1) height = 1;
	switch (format) {
	case PIXFMT_RGB8: return (size_t)width * height * 3;
	case PIXFMT_RGBA8: return (size_t)width * height * 4;
	case PIXFMT_BC1: return (size_t)((width + 3) / 4) * ((height + 3) / 4) * 8;
	case PIXFMT_BC2:
	case PIXFMT_BC3:
	case PIXFMT_BC7: return (size_t)((width + 3) / 4) * ((height + 3) / 4) * 16;
	}
	return 0;
}

static int levelDim(int dim, int level)
{
	dim >>= level;
	return dim < 1 ? 1 : dim;
}

/* Fills in the size fields from format/width/height/layers/levels. */
static void computeLayout(codec_image_t* img)
{
	img->layerSize = 0;
	for (int l = 0; l < img->levels; l++) {
		img->levelSize[l] = codec_level_size(img->format, levelDim(img->width, l), levelDim(img->height, l));
		img->layerSize += img->levelSize[l];
	}
	img->size = img->layerSize * img->layers;
}

static uint8_t* levelData(codec_image_t* img, int layer, int level)
{
	uint8_t* p = img->data + img->layerSize * layer;
	for (int l = 0; l < level; l++) {
		p += img->levelSize[l];
	}
	return p;
}

void codec_free(codec_image_t* img)
{
	free(img->data);
	memset(img, 0, sizeof(*img));
}

int codec_from_raw(int comp, int width, int height, const uint8_t* pixels, codec_image_t* img)
{
	memset(img, 0, sizeof(*img));
	if (width >= (1 << 15) || height >= (1 << 15) || width <= 0 || height <= 0) {
		return 1;
	}
	img->format = comp == 3 ? PIXFMT_RGB8 : PIXFMT_RGBA8;
	img->width = width;
	img->height = height;
	img->layers = 1;
	img->levels = 1;
	computeLayout(img);
	img->data = malloc(img->size);
	if (!img->data) {
		return 1;
	}
	size_t n = (size_t)width * height;
	if (comp == 1) {
		for (size_t i = 0; i < n; i++) {
			uint8_t v = pixels[i];
			img->data[i * 4 + 0] = v;
			img->data[i * 4 + 1] = v;
			img->data[i * 4 + 2] = v;
			img->data[i * 4 + 3] = 255;
		}
	}
	else {
		memcpy(img->data, pixels, n * comp);
	}
	return 0;
}

/* ===========
** Targa image (core_image.cpp targa_c::Load)
*/

static int loadTGA(const uint8_t* buf, size_t len, int headerOnly, codec_image_t* img, const char** err)
{
	if (len < 18) {
		return failed(err, "couldn't read header");
	}
	int idLen = buf[0];
	int colorMapType = buf[1];
	int imgType = buf[2];
	int width = buf[12] | (buf[13] << 8);
	int height = buf[14] | (buf[15] << 8);
	int depth = buf[16];
	int descriptor = buf[17];
	if (colorMapType) {
		return failed(err, "color mapped images not supported");
	}
	if (headerOnly) {
		img->width = width;
		img->height = height;
		img->layers = 1;
		img->levels = 1;
		return 0;
	}
	int type;
	if ((imgType & 7) == 3 && depth == 8) type = 1;
	else if ((imgType & 7) == 2 && depth == 24) type = 3;
	else if ((imgType & 7) == 2 && depth == 32) type = 4;
	else return failed(err, "unsupported image type");
	int comp = depth >> 3;
	int rowSize = width * comp;
	size_t pos = 18 + idLen;
	uint8_t* dat = calloc((size_t)height * rowSize + 1, 1);
	if (!dat) {
		return failed(err, "out of memory");
	}
	int flipV = !(descriptor & 0x20);
	if (imgType & 8) {
		for (int row = 0; row < height; row++) {
			int rowBase = (flipV ? height - row - 1 : row) * rowSize;
			int x = 0;
			do {
				if (pos >= len) break;
				uint8_t rlehdr = buf[pos++];
				int rlen = ((rlehdr & 0x7F) + 1) * comp;
				if (x + rlen > rowSize) {
					free(dat);
					return failed(err, "invalid RLE coding (overlong row)");
				}
				if (rlehdr & 0x80) {
					uint8_t rpk[4] = { 0 };
					for (int c = 0; c < comp && pos < len; c++) rpk[c] = buf[pos++];
					for (int c = 0; c < rlen; c++, x++) dat[rowBase + x] = rpk[c % comp];
				}
				else {
					size_t avail = len - pos < (size_t)rlen ? len - pos : (size_t)rlen;
					memcpy(dat + rowBase + x, buf + pos, avail);
					pos += avail;
					x += rlen;
				}
			} while (x < rowSize);
		}
	}
	else {
		for (int r = 0; r < height; r++) {
			int row = flipV ? height - 1 - r : r;
			size_t avail = pos < len ? len - pos : 0;
			if (avail > (size_t)rowSize) avail = rowSize;
			memcpy(dat + (size_t)row * rowSize, buf + pos, avail);
			pos += avail;
		}
	}
	if (comp == 3 || comp == 4) {
		uint8_t* p = dat;
		for (size_t i = 0; i < (size_t)width * height; ++i, p += comp) {
			uint8_t t = p[0];
			p[0] = p[2];
			p[2] = t;
		}
	}
	int rc = codec_from_raw(type, width, height, dat, img);
	free(dat);
	return rc ? failed(err, "invalid image size") : 0;
}

/* ===========
** PNG/JPEG/GIF images through stb_image
*/

static int loadSTB(const uint8_t* buf, size_t len, int kind, int headerOnly, codec_image_t* img, const char** err)
{
	int x, y, inComp;
	if (!stbi_info_from_memory(buf, (int)len, &x, &y, &inComp)) {
		return failed(err, "cannot read image file (file is corrupt?)");
	}
	int comp;
	if (kind == 'J') {
		if (inComp != 1 && inComp != 3) {
			return failed(err, "unsupported component count");
		}
		comp = inComp;
	}
	else if (kind == 'P') {
		comp = (inComp == 1 || inComp == 3) ? 3 : 4;
	}
	else {
		comp = 4;
	}
	if (headerOnly) {
		img->width = x;
		img->height = y;
		img->layers = 1;
		img->levels = 1;
		return 0;
	}
	stbi_uc* data = stbi_load_from_memory(buf, (int)len, &x, &y, &inComp, comp);
	if (!data || (kind == 'G' && inComp != 4)) {
		stbi_image_free(data);
		return failed(err, "cannot decode image file");
	}
	int rc = codec_from_raw(comp, x, y, data, img);
	stbi_image_free(data);
	return rc ? failed(err, "invalid image size") : 0;
}

/* ===========
** WebP images through libwebp (third_party/libwebp): RGBA when the image
** has alpha, otherwise RGB, as PNG
*/

static int loadWebP(const uint8_t* buf, size_t len, int headerOnly, codec_image_t* img, const char** err)
{
	WebPBitstreamFeatures features;
	if (WebPGetFeatures(buf, len, &features) != VP8_STATUS_OK) {
		return failed(err, "cannot read image file (file is corrupt?)");
	}
	if (features.has_animation) {
		return failed(err, "unsupported image file format");
	}
	if (headerOnly) {
		img->width = features.width;
		img->height = features.height;
		img->layers = 1;
		img->levels = 1;
		return 0;
	}
	int comp = features.has_alpha ? 4 : 3;
	int x, y;
	uint8_t* data = comp == 4 ? WebPDecodeRGBA(buf, len, &x, &y) : WebPDecodeRGB(buf, len, &x, &y);
	if (!data) {
		return failed(err, "cannot decode image file");
	}
	int rc = codec_from_raw(comp, x, y, data, img);
	WebPFree(data);
	return rc ? failed(err, "invalid image size") : 0;
}

/* ===========
** DDS image, optionally zstd compressed (core_image.cpp dds_c::Load,
** gli::load_dds)
*/

#define DDS_MAGIC 0x20534444u
#define FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

static uint32_t rd32(const uint8_t* p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Decompresses at most maxOut bytes of a zstd stream (all if maxOut is 0). */
static uint8_t* zstdDecompress(const uint8_t* buf, size_t len, size_t maxOut, size_t* outLen)
{
	unsigned long long full = ZSTD_getFrameContentSize(buf, len);
	size_t cap;
	if (maxOut) {
		cap = maxOut;
	}
	else if (full != ZSTD_CONTENTSIZE_UNKNOWN && full != ZSTD_CONTENTSIZE_ERROR) {
		cap = (size_t)full;
	}
	else {
		cap = len * 4 + 4096;
	}
	uint8_t* out = malloc(cap ? cap : 1);
	if (!out) {
		return NULL;
	}
	ZSTD_DStream* ds = ZSTD_createDStream();
	ZSTD_inBuffer in = { buf, len, 0 };
	ZSTD_outBuffer ob = { out, cap, 0 };
	for (;;) {
		size_t r = ZSTD_decompressStream(ds, &ob, &in);
		if (ZSTD_isError(r)) {
			ZSTD_freeDStream(ds);
			free(out);
			return NULL;
		}
		if (ob.pos == ob.size) {
			if (maxOut) break;
			if (r == 0 && in.pos == in.size) break;
			size_t ncap = ob.size * 2;
			uint8_t* n = realloc(out, ncap);
			if (!n) {
				ZSTD_freeDStream(ds);
				free(out);
				return NULL;
			}
			out = n;
			ob.dst = out;
			ob.size = ncap;
		}
		else if (r == 0 || in.pos == in.size) {
			break;
		}
	}
	ZSTD_freeDStream(ds);
	*outLen = ob.pos;
	return out;
}

static int loadDDS(const uint8_t* buf, size_t len, int headerOnly, codec_image_t* img, const char** err)
{
	uint8_t* owned = NULL;
	if (len >= 4 && rd32(buf) == 0xFD2FB528u) {
		size_t outLen = 0;
		owned = zstdDecompress(buf, len, headerOnly ? 148 : 0, &outLen);
		if (!owned) {
			return failed(err, "zstd decompression failed");
		}
		buf = owned;
		len = outLen;
	}
	int rc = 1;
	if (len < 128 || rd32(buf) != DDS_MAGIC) {
		failed(err, "not a DDS file");
		goto done;
	}
	const uint8_t* h = buf + 4;
	uint32_t flags = rd32(h + 4);
	int height = (int)rd32(h + 8);
	int width = (int)rd32(h + 12);
	int mips = (flags & 0x20000) ? (int)rd32(h + 24) : 1;
	const uint8_t* pf = h + 72;
	uint32_t pfFlags = rd32(pf + 4);
	uint32_t fourCC = rd32(pf + 8);
	uint32_t bitCount = rd32(pf + 12);
	uint32_t rMask = rd32(pf + 16), aMask = rd32(pf + 28);
	size_t dataOff = 128;
	int layers = 1;
	int format = PIXFMT_NONE;
	int swapRB = 0, expandRGB = 0;
	if (mips < 1) mips = 1;
	if ((pfFlags & 0x4) && fourCC == FOURCC('D', 'X', '1', '0')) {
		if (len < 148) {
			failed(err, "truncated DX10 header");
			goto done;
		}
		uint32_t dxgi = rd32(buf + 128);
		uint32_t arraySize = rd32(buf + 128 + 12);
		layers = arraySize ? (int)arraySize : 1;
		dataOff = 148;
		img->srgb = dxgi == 29 || dxgi == 91 || dxgi == 72 || dxgi == 75 || dxgi == 78 || dxgi == 99;
		switch (dxgi) {
		case 28: case 29: format = PIXFMT_RGBA8; break;
		case 87: case 91: format = PIXFMT_RGBA8; swapRB = 1; break;
		case 71: case 72: format = PIXFMT_BC1; break;
		case 74: case 75: format = PIXFMT_BC2; break;
		case 77: case 78: format = PIXFMT_BC3; break;
		case 98: case 99: format = PIXFMT_BC7; break;
		}
	}
	else if (pfFlags & 0x4) {
		if (fourCC == FOURCC('D', 'X', 'T', '1')) format = PIXFMT_BC1;
		else if (fourCC == FOURCC('D', 'X', 'T', '3')) format = PIXFMT_BC2;
		else if (fourCC == FOURCC('D', 'X', 'T', '5')) format = PIXFMT_BC3;
	}
	else if (bitCount == 32) {
		format = PIXFMT_RGBA8;
		swapRB = rMask == 0x00FF0000u;
		if (!(pfFlags & 0x1) || !aMask) {
			/* X8 formats: alpha is forced to one */
			expandRGB = 2;
		}
	}
	else if (bitCount == 24) {
		format = PIXFMT_RGB8;
		swapRB = rMask == 0x00FF0000u;
	}
	if (format == PIXFMT_NONE) {
		failed(err, "unsupported DDS format");
		goto done;
	}
	if (mips > CODEC_MAX_LEVELS) mips = CODEC_MAX_LEVELS;
	img->format = format;
	img->width = width;
	img->height = height;
	img->layers = layers;
	img->levels = mips;
	computeLayout(img);
	if (headerOnly) {
		rc = 0;
		goto done;
	}
	if (dataOff + img->size > len) {
		failed(err, "truncated DDS file");
		goto done;
	}
	if (owned && dataOff == 0) {
		img->data = owned;
		owned = NULL;
	}
	else {
		img->data = malloc(img->size ? img->size : 1);
		if (!img->data) {
			failed(err, "out of memory");
			goto done;
		}
		memcpy(img->data, buf + dataOff, img->size);
	}
	if (format == PIXFMT_RGBA8 && (swapRB || expandRGB)) {
		for (size_t i = 0; i + 3 < img->size; i += 4) {
			if (swapRB) {
				uint8_t t = img->data[i];
				img->data[i] = img->data[i + 2];
				img->data[i + 2] = t;
			}
			if (expandRGB) img->data[i + 3] = 255;
		}
	}
	else if (format == PIXFMT_RGB8 && swapRB) {
		for (size_t i = 0; i + 2 < img->size; i += 3) {
			uint8_t t = img->data[i];
			img->data[i] = img->data[i + 2];
			img->data[i + 2] = t;
		}
	}
	rc = 0;
done:
	free(owned);
	if (rc && img->data) {
		free(img->data);
		img->data = NULL;
	}
	return rc;
}

/* ===========
** Loader selection (image_c::LoaderForFile)
*/

static int endsWith(const char* s, const char* suffix)
{
	size_t ls = strlen(s), lx = strlen(suffix);
	return ls >= lx && strcasecmp(s + ls - lx, suffix) == 0;
}

int codec_load(const uint8_t* buf, size_t len, const char* nameHint, int headerOnly, codec_image_t* img, const char** err)
{
	memset(img, 0, sizeof(*img));
	if (err) *err = NULL;
	const char* name = nameHint ? nameHint : "";
	if (endsWith(name, ".dds.zst") || endsWith(name, ".dds")) {
		return loadDDS(buf, len, headerOnly, img, err);
	}
	if (len < 4) {
		return failed(err, "cannot read image file (file is corrupt?)");
	}
	if (buf[0] == 0xFF && buf[1] == 0xD8) {
		return loadSTB(buf, len, 'J', headerOnly, img, err);
	}
	uint32_t magic = rd32(buf);
	if (magic == 0x474E5089u) {
		return loadSTB(buf, len, 'P', headerOnly, img, err);
	}
	if (magic == 0x38464947u) {
		return loadSTB(buf, len, 'G', headerOnly, img, err);
	}
	if (magic == DDS_MAGIC) {
		return loadDDS(buf, len, headerOnly, img, err);
	}
	if (magic == 0x46464952u && len >= 12 && memcmp(buf + 8, "WEBP", 4) == 0) {  /* RIFF....WEBP */
		return loadWebP(buf, len, headerOnly, img, err);
	}
	if ((buf[1] == 0 && (buf[2] == 2 || buf[2] == 3 || buf[2] == 10 || buf[2] == 11)) || (buf[1] == 1 && (buf[2] == 1 || buf[2] == 9))) {
		return loadTGA(buf, len, headerOnly, img, err);
	}
	return failed(err, "unsupported image file format");
}

/* ===========
** Texture preparation (r_tex_c::BuildMipSet, TranscodeTexture)
*/

static int transcodeToRGBA(codec_image_t* img, int dropFinest)
{
	int first = (dropFinest && img->levels > 1) ? 1 : 0;
	codec_image_t out;
	memset(&out, 0, sizeof(out));
	out.format = PIXFMT_RGBA8;
	out.width = levelDim(img->width, first);
	out.height = levelDim(img->height, first);
	out.layers = img->layers;
	out.levels = img->levels - first;
	computeLayout(&out);
	out.data = malloc(out.size ? out.size : 1);
	if (!out.data) {
		return 1;
	}
	uint8_t rgba[64];
	for (int layer = 0; layer < out.layers; layer++) {
		for (int lv = 0; lv < out.levels; lv++) {
			int w = levelDim(out.width, lv), h = levelDim(out.height, lv);
			const uint8_t* src = levelData(img, layer, lv + first);
			uint8_t* dst = levelData(&out, layer, lv);
			int bw = (w + 3) / 4, bh = (h + 3) / 4;
			int blockBytes = img->format == PIXFMT_BC1 ? 8 : 16;
			for (int by = 0; by < bh; by++) {
				for (int bx = 0; bx < bw; bx++) {
					switch (img->format) {
					case PIXFMT_BC1: bcdec_bc1(src, rgba, 16); break;
					case PIXFMT_BC2: bcdec_bc2(src, rgba, 16); break;
					case PIXFMT_BC3: bcdec_bc3(src, rgba, 16); break;
					case PIXFMT_BC7: bcdec_bc7(src, rgba, 16); break;
					}
					src += blockBytes;
					int rows = h - by * 4 < 4 ? h - by * 4 : 4;
					int cols = w - bx * 4 < 4 ? w - bx * 4 : 4;
					for (int r = 0; r < rows; r++) {
						memcpy(dst + ((size_t)(by * 4 + r) * w + bx * 4) * 4, rgba + r * 16, (size_t)cols * 4);
					}
				}
			}
		}
	}
	codec_free(img);
	*img = out;
	return 0;
}

int codec_prepare(codec_image_t* img, int flags, int maxDim, int haveBC7, int haveS3TC)
{
	if (img->format == PIXFMT_BC7 && !haveBC7) {
		if (transcodeToRGBA(img, 1)) return 1;
	}
	else if (isBlockFormat(img->format) && img->format != PIXFMT_BC7 && !haveS3TC) {
		if (transcodeToRGBA(img, 0)) return 1;
	}
	/* Drop finer levels while both sides exceed the maximum dimension */
	if (maxDim > 0) {
		int shrinks = 0;
		int w = img->width, h = img->height;
		while (w > maxDim && h > maxDim) {
			w /= 2;
			h /= 2;
			shrinks++;
		}
		if (shrinks && shrinks < img->levels) {
			codec_image_t out = *img;
			out.width = levelDim(img->width, shrinks);
			out.height = levelDim(img->height, shrinks);
			out.levels = img->levels - shrinks;
			computeLayout(&out);
			out.data = malloc(out.size ? out.size : 1);
			if (!out.data) return 1;
			for (int layer = 0; layer < img->layers; layer++) {
				memcpy(levelData(&out, layer, 0), levelData(img, layer, shrinks), out.layerSize);
			}
			free(img->data);
			*img = out;
		}
	}
	/* Generate mipmaps for uncompressed single-level textures */
	if (!isBlockFormat(img->format) && img->levels == 1 && !(flags & TF_NOMIPMAP)) {
		int maxSide = img->width > img->height ? img->width : img->height;
		int levels = 1;
		while ((maxSide >> levels) > 0 && levels < CODEC_MAX_LEVELS) levels++;
		codec_image_t out = *img;
		out.levels = levels;
		computeLayout(&out);
		out.data = malloc(out.size ? out.size : 1);
		if (!out.data) return 1;
		int comp = img->format == PIXFMT_RGBA8 ? 4 : 3;
		for (int layer = 0; layer < img->layers; layer++) {
			memcpy(levelData(&out, layer, 0), levelData(img, layer, 0), img->levelSize[0]);
			for (int lv = 1; lv < levels; lv++) {
				int sw = levelDim(out.width, lv - 1), sh = levelDim(out.height, lv - 1);
				int dw = levelDim(out.width, lv), dh = levelDim(out.height, lv);
				stbir_resize_uint8_srgb_edgemode(
					levelData(&out, layer, lv - 1), sw, sh, sw * comp,
					levelData(&out, layer, lv), dw, dh, dw * comp,
					comp, comp == 4 ? 3 : STBIR_ALPHA_CHANNEL_NONE, 0, STBIR_EDGE_CLAMP);
			}
		}
		free(img->data);
		*img = out;
	}
	return 0;
}
