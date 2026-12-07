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
