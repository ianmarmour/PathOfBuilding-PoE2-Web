/*
** codec.wasm: the image decoder run by the decode workers (decoder.js).
**
** codec_decode() decodes a file and prepares it for upload exactly as a
** synchronous load in the main module does (codec_load + codec_prepare), and
** returns a result block the worker reads:
**   int32 [0] error (0 = ok), [1] format, [2] srgb, [3] width, [4] height,
**         [5] layers, [6] levels, [7] data pointer, [8] data size,
**         [9..9+16) level sizes (bytes per layer), [25] error message pointer
*/
#include "codec.h"

#include <stdlib.h>
#include <string.h>
#include <emscripten.h>
#include "zstd.h"

static int32_t result[26];
static codec_image_t img;
static bool haveImg;

EMSCRIPTEN_KEEPALIVE int32_t* codec_decode(const uint8_t* buf, size_t len, const char* name, int flags,
	int maxDim, int haveBC7, int haveS3TC, int headerOnly)
{
	if (haveImg) {
		codec_free(&img);
		haveImg = false;
	}
	memset(result, 0, sizeof(result));
	const char* err = NULL;
	int rc = codec_load(buf, len, name, headerOnly, &img, &err);
	if (rc) {
		result[0] = rc;
		result[25] = (int32_t)(uintptr_t)(err ? err : "cannot load image");
		return result;
	}
	haveImg = true;
	if (!headerOnly) {
		codec_prepare(&img, flags, maxDim, haveBC7, haveS3TC);
	}
	result[1] = img.format;
	result[2] = img.srgb;
	result[3] = img.width;
	result[4] = img.height;
	result[5] = img.layers;
	result[6] = img.levels;
	result[7] = (int32_t)(uintptr_t)img.data;
	result[8] = (int32_t)img.size;
	for (int i = 0; i < 16; i++) {
		result[9 + i] = (int32_t)img.levelSize[i];
	}
	return result;
}

/* Frees the last decoded image */
EMSCRIPTEN_KEEPALIVE void codec_release(void)
{
	if (haveImg) {
		codec_free(&img);
		haveImg = false;
	}
}

/*
** Streaming zstd decompression, for the core pack (worker.js fetchCore):
** unzstd_begin(), then unzstd_feed() for each downloaded chunk: it decodes
** from in[*inPos..inLen) into out[0..outCap) and returns the bytes written
** (call again while it fills out or input remains), or -1 on an error.
** unzstd_end() frees the decoder.
*/
static ZSTD_DStream* unzstd;

EMSCRIPTEN_KEEPALIVE int unzstd_begin(void)
{
	if (!unzstd) {
		unzstd = ZSTD_createDStream();
	}
	return unzstd && !ZSTD_isError(ZSTD_initDStream(unzstd));
}

EMSCRIPTEN_KEEPALIVE int32_t unzstd_feed(const uint8_t* in, size_t inLen, size_t* inPos, uint8_t* out, size_t outCap)
{
	ZSTD_inBuffer ib = { in, inLen, *inPos };
	ZSTD_outBuffer ob = { out, outCap, 0 };
	size_t r = ZSTD_decompressStream(unzstd, &ob, &ib);
	*inPos = ib.pos;
	return ZSTD_isError(r) ? -1 : (int32_t)ob.pos;
}

EMSCRIPTEN_KEEPALIVE void unzstd_end(void)
{
	ZSTD_freeDStream(unzstd);
	unzstd = NULL;
}
