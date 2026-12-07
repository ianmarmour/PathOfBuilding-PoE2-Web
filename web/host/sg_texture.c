/*
** Textures (r_texture.cpp).
**
** SimpleGraphic loads "ASYNC" images on worker threads and everything else
** synchronously. Here, files that are already in memory (fonts, files the
** program wrote) are decoded synchronously, as natively. Program assets that
** are fetched from the server (Assets/, TreeData/...) are decoded by the
** JavaScript decode workers in the background, so loading them never blocks
** a frame. Their sizes are known in advance from the asset manifest, so
** ImageSize() still answers immediately, exactly as after a synchronous
** load; until the pixels arrive the texture draws as SimpleGraphic draws
** any texture that is not loaded yet (transparent black).
*/
#include "sg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <emscripten.h>

static sg_tex_t** texById;
static int texIdCap;
static int nextTexId = 1;
static int freeIds[4096];
static int numFreeIds;

static const uint8_t t_whiteImage[64] = {
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};
static const uint8_t t_defaultTexture[64] = {
	0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F,
	0x7F, 0x7F, 0x7F, 0x00, 0x00, 0x00, 0x7F, 0x7F,
	0x7F, 0x7F, 0x7F, 0x00, 0x00, 0x00, 0x00, 0x7F,
	0x7F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F,
	0x7F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F,
	0x7F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F,
	0x7F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F,
	0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F,
};


void tex_Init(void)
{
}

sg_tex_t* tex_ById(int id)
{
	return (id > 0 && id < texIdCap) ? texById[id] : NULL;
}

static sg_tex_t* texAlloc(const char* fileName, int flags)
{
	sg_tex_t* tex = calloc(1, sizeof(sg_tex_t));
	int id = numFreeIds ? freeIds[--numFreeIds] : nextTexId++;
	if (id >= texIdCap) {
		int ncap = texIdCap ? texIdCap * 2 : 1024;
		while (ncap <= id) ncap *= 2;
		texById = realloc(texById, sizeof(sg_tex_t*) * ncap);
		memset(texById + texIdCap, 0, sizeof(sg_tex_t*) * (ncap - texIdCap));
		texIdCap = ncap;
	}
	texById[id] = tex;
	tex->id = id;
	tex->flags = flags;
	tex->status = TEX_INIT;
	tex->fileName = sg_strdup(fileName ? fileName : "");
	return tex;
}

static void upload(sg_tex_t* tex, codec_image_t* img, int flags)
{
	codec_prepare(img, flags, r.texMaxDim, r.texBC7, r.texS3TC);
	js_tex_upload(tex->id, flags, img->format, img->srgb, img->width, img->height, img->layers, img->levels, img->data, img->levelSize);
}

static void uploadRaw(sg_tex_t* tex, int comp, const uint8_t* data)
{
	codec_image_t img;
	codec_from_raw(comp, 8, 8, data, &img);
	upload(tex, &img, TF_NOMIPMAP);
	codec_free(&img);
}

static uint8_t* readFile(const char* path, size_t* len)
{
	FILE* f = fopen(path, "rb");
	if (!f) {
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (n < 0) {
		fclose(f);
		return NULL;
	}
	uint8_t* buf = malloc(n ? n : 1);
	size_t got = fread(buf, 1, n, f);
	fclose(f);
	*len = got;
	return buf;
}

/* r_tex_c::LoadFile, synchronous */
static void loadFileSync(sg_tex_t* tex)
{
	if (strcasecmp(tex->fileName, "@white") == 0) {
		uploadRaw(tex, 1, t_whiteImage);
		tex->stackLayers = 1;
		tex->status = TEX_DONE;
		return;
	}
	if (strcasecmp(tex->fileName, "@black") == 0) {
		static const uint8_t black[64 * 4];
		uploadRaw(tex, 4, black);
		tex->stackLayers = 1;
		tex->status = TEX_DONE;
		return;
	}
	size_t len = 0;
	uint8_t* buf = readFile(tex->fileName, &len);
	if (!buf) {
		con_Warning("'%s' doesn't exist or cannot be opened", tex->fileName);
	}
	else {
		codec_image_t img;
		const char* err = NULL;
		tex->error = codec_load(buf, len, tex->fileName, 0, &img, &err);
		free(buf);
		if (!tex->error) {
			tex->fileWidth = img.width;
			tex->fileHeight = img.height;
			tex->stackLayers = img.layers;
			upload(tex, &img, tex->flags);
			codec_free(&img);
			tex->status = TEX_DONE;
			return;
		}
		con_Warning("'%s': %s", tex->fileName, err ? err : "cannot load image");
	}
	uploadRaw(tex, 1, t_defaultTexture);
	tex->stackLayers = 1;
	tex->status = TEX_DONE;
}

/* Starts loading: in the background for fetched assets and ASYNC loads,
** synchronously otherwise. */
static void startLoad(sg_tex_t* tex)
{
	if (tex->fileName[0] == '@') {
		loadFileSync(tex);
		return;
	}
	int info[3] = { 0, 0, 0 };
	int isAsset = js_asset_info(tex->fileName, info);
	if (isAsset || (tex->flags & TF_ASYNC)) {
		if (info[0] > 0) {
			tex->fileWidth = info[0];
			tex->fileHeight = info[1];
			tex->stackLayers = info[2];
			tex->status = TEX_SIZE_KNOWN;
		}
		else {
			tex->status = TEX_IN_QUEUE;
		}
		js_tex_load(tex->id, tex->fileName, tex->flags, (tex->flags & TF_ASYNC) ? tex->loadPri : 0x7FFFFFFF);
		return;
	}
	loadFileSync(tex);
}

sg_tex_t* tex_Create(const char* fileName, int flags)
{
	sg_tex_t* tex = texAlloc(fileName, flags);
	startLoad(tex);
	return tex;
}

sg_tex_t* tex_CreateFromImage(codec_image_t* img, int flags)
{
	sg_tex_t* tex = texAlloc(NULL, flags);
	tex->fileWidth = img->width;
	tex->fileHeight = img->height;
	tex->stackLayers = img->layers;
	upload(tex, img, flags);
	codec_free(img);
	tex->status = TEX_DONE;
	return tex;
}

void tex_Free(sg_tex_t* tex)
{
	if (!tex) return;
	js_tex_free(tex->id);
	texById[tex->id] = NULL;
	if (numFreeIds < (int)(sizeof(freeIds) / sizeof(freeIds[0]))) {
		freeIds[numFreeIds++] = tex->id;
	}
	free(tex->fileName);
	free(tex);
}

/* Reads the image header when the size is needed before the background
** load has determined it. */
static void loadHeaderSync(sg_tex_t* tex)
{
	size_t len = 0;
	uint8_t* buf = readFile(tex->fileName, &len);
	codec_image_t img;
	if (buf && codec_load(buf, len, tex->fileName, 1, &img, NULL) == 0) {
		tex->fileWidth = img.width;
		tex->fileHeight = img.height;
		tex->stackLayers = img.layers;
	}
	free(buf);
	tex->status = TEX_SIZE_KNOWN;
}

void tex_ForceLoad(sg_tex_t* tex)
{
	if (tex->status == TEX_INIT) {
		startLoad(tex);
	}
	if (tex->status == TEX_IN_QUEUE || tex->status == TEX_PROCESSING) {
		js_tex_priority(tex->id, 0x7FFFFFFF);
		if (tex->fileWidth == 0) {
			loadHeaderSync(tex);
		}
	}
	else if (tex->status == TEX_SIZE_KNOWN) {
		js_tex_priority(tex->id, 0x7FFFFFFF);
	}
}

void tex_AbortLoad(sg_tex_t* tex)
{
	if (tex->status >= TEX_IN_QUEUE && tex->status < TEX_DONE) {
		js_tex_free(tex->id);
		tex->status = TEX_INIT;
	}
}

int tex_AsyncCount(void)
{
	int n = 0;
	for (int i = 1; i < texIdCap; i++) {
		sg_tex_t* tex = texById[i];
		if (tex && (tex->flags & TF_ASYNC) && (tex->status == TEX_IN_QUEUE || tex->status == TEX_PROCESSING)) {
			n++;
		}
	}
	return n;
}

/* Called by the JavaScript side as a background load progresses:
** status is TEX_SIZE_KNOWN (size determined) or TEX_DONE (uploaded); on
** failure, status is TEX_DONE with error set and the default texture is
** uploaded here, as SimpleGraphic does. */
EMSCRIPTEN_KEEPALIVE void pobweb_tex_event(int id, int status, int width, int height, int layers, int error)
{
	sg_tex_t* tex = tex_ById(id);
	if (!tex || tex->status == TEX_INIT) {
		return;
	}
	if (error) {
		tex->error = error;
		uploadRaw(tex, 1, t_defaultTexture);
		tex->stackLayers = tex->stackLayers ? tex->stackLayers : 1;
		tex->status = TEX_DONE;
		return;
	}
	if (tex->fileWidth == 0 && width > 0) {
		tex->fileWidth = width;
		tex->fileHeight = height;
	}
	if (layers > 0) {
		tex->stackLayers = layers;
	}
	if (status > tex->status) {
		tex->status = status;
	}
}
