/*
** Image decoding for the browser host: the formats SimpleGraphic loads
** (core/core_image.cpp), decoded the same way (stb_image for PNG/JPEG, the
** SimpleGraphic TGA reader, DDS optionally compressed with zstd, libwebp
** for WebP).
**
** This file is compiled twice: into the main module (synchronous loads) and
** into codec.wasm, which the decode workers run (asynchronous loads).
*/
#ifndef POBWEB_CODEC_H
#define POBWEB_CODEC_H

#include <stddef.h>
#include <stdint.h>

/* Pixel formats; values are shared with the JavaScript side (gl.js). */
enum {
	PIXFMT_NONE = 0,
	PIXFMT_RGB8 = 1,
	PIXFMT_RGBA8 = 2,
	PIXFMT_BC1 = 3,   /* DXT1 */
	PIXFMT_BC2 = 4,   /* DXT3 */
	PIXFMT_BC3 = 5,   /* DXT5 */
	PIXFMT_BC7 = 6,
};

/* Texture flags, as SimpleGraphic's TF_* */
enum {
	TF_CLAMP = 0x01,
	TF_NOMIPMAP = 0x02,
	TF_NEAREST = 0x04,
	TF_ASYNC = 0x08,
};

#define CODEC_MAX_LEVELS 16

typedef struct {
	int format;
	int srgb;               /* sRGB-encoded (DDS *_SRGB formats) */
	int width, height;      /* extent of level 0 */
	int layers, levels;
	size_t levelSize[CODEC_MAX_LEVELS];   /* bytes of one layer at each level */
	size_t layerSize;       /* bytes of all levels of one layer */
	uint8_t* data;          /* layer-major, then level (DDS order) */
	size_t size;
} codec_image_t;

/* Decodes an image file. Returns 0 on success; on failure *err names the
** reason. nameHint is the file name (used like SimpleGraphic, for
** extension-based detection). If headerOnly, only the extent is filled in. */
int codec_load(const uint8_t* buf, size_t len, const char* nameHint, int headerOnly, codec_image_t* img, const char** err);

/* SimpleGraphic's r_tex_c::BuildMipSet and format fallback, applied to a
** decoded image before upload:
** - generate a full mip chain for uncompressed single-level images unless
**   TF_NOMIPMAP (sRGB-correct resize with edge clamp, as SimpleGraphic);
** - drop finer levels while both sides exceed maxDim;
** - when BC7 is not supported, transcode BC7 to RGBA8 (dropping the finest
**   level when coarser ones exist); BC1-3 are transcoded likewise when S3TC
**   is not supported. */
int codec_prepare(codec_image_t* img, int flags, int maxDim, int haveBC7, int haveS3TC);

void codec_free(codec_image_t* img);

/* Size in bytes of one layer of one level. */
size_t codec_level_size(int format, int width, int height);

/* Image types for raw images (SimpleGraphic IMGTYPE_*): 1 = gray, 3 = RGB,
** 4 = RGBA. Gray is expanded to RGBA, as SimpleGraphic's L8 texture
** (swizzle RRR1) samples. */
int codec_from_raw(int comp, int width, int height, const uint8_t* pixels, codec_image_t* img);

#endif
