/*
** The renderer front-end (r_main.cpp): draw layers record commands during
** OnFrame; at the end of the frame the layers are sorted, hashed (identical
** frames are not drawn again) and turned into batches of quads, which the
** JavaScript side draws with WebGL 2 using SimpleGraphic's shaders.
*/
#include "sg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>

sg_renderer_t r;

/* ==================== Layers ==================== */

enum { CMD_VIEWPORT = 1, CMD_BIND, CMD_COLOR, CMD_QUAD };

typedef struct {
	uint32_t cmd;
	sg_viewport_t vp;
} cmdViewport_t;

typedef struct {
	uint32_t cmd;
	sg_tex_t* tex;
} cmdBind_t;

typedef struct {
	uint32_t cmd;
	float col[4];
} cmdColor_t;

typedef struct {
	uint32_t cmd;
	float s[4], t[4], x[4], y[4];
	int32_t stackLayer;
} cmdQuad_t;

struct sg_layer_s {
	int layer, subLayer;
	uint8_t* cmd;
	size_t cursor, cap;
	size_t numCmd;
};

static sg_layer_t** layerList;
static int numLayer, layerListSize;

static void* layerNewCommand(sg_layer_t* l, size_t size)
{
	if (l->cursor + size > l->cap) {
		size_t ncap = l->cap ? l->cap * 2 : 65536;
		while (ncap < l->cursor + size) ncap *= 2;
		l->cmd = realloc(l->cmd, ncap);
		l->cap = ncap;
	}
	void* p = l->cmd + l->cursor;
	l->cursor += size;
	l->numCmd++;
	return p;
}

static sg_layer_t* layerNew(int layer, int subLayer)
{
	sg_layer_t* l = calloc(1, sizeof(sg_layer_t));
	l->layer = layer;
	l->subLayer = subLayer;
	return l;
}

static void layerSetViewport(sg_layer_t* l, const sg_viewport_t* vp)
{
	cmdViewport_t* c = layerNewCommand(l, sizeof(cmdViewport_t));
	c->cmd = CMD_VIEWPORT;
	c->vp = *vp;
}

void r_LayerBind(sg_tex_t* tex)
{
	cmdBind_t* c = layerNewCommand(r.curLayer, sizeof(cmdBind_t));
	c->cmd = CMD_BIND;
	c->tex = tex;
}

void r_LayerColor(const float* col)
{
	cmdColor_t* c = layerNewCommand(r.curLayer, sizeof(cmdColor_t));
	c->cmd = CMD_COLOR;
	memcpy(c->col, col, sizeof(float) * 4);
}

void r_LayerQuad(float s0, float t0, float x0, float y0, float s1, float t1, float x1, float y1,
	float s2, float t2, float x2, float y2, float s3, float t3, float x3, float y3, int stackLayer)
{
	cmdQuad_t* c = layerNewCommand(r.curLayer, sizeof(cmdQuad_t));
	c->cmd = CMD_QUAD;
	c->s[0] = s0; c->s[1] = s1; c->s[2] = s2; c->s[3] = s3;
	c->t[0] = t0; c->t[1] = t1; c->t[2] = t2; c->t[3] = t3;
	c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3;
	c->y[0] = y0; c->y[1] = y1; c->y[2] = y2; c->y[3] = y3;
	c->stackLayer = stackLayer;
}

/* ==================== Init / frame ==================== */

void r_Init(bool dpiAware)
{
	r.apiDpiAware = dpiAware;
	r.clearColor[0] = r.clearColor[1] = r.clearColor[2] = 0.0f;
	r.clearColor[3] = 1.0f;
	numLayer = 1;
	layerListSize = 16;
	layerList = malloc(sizeof(sg_layer_t*) * layerListSize);
	layerList[0] = layerNew(0, 0);
	r.curLayer = layerList[0];
	tex_Init();
	r.whiteImage = r_RegisterShader("@white", 0);
	r_RegisterShader("@black", 0);
	font_InitAll();
	r.initialised = true;
}

void r_BeginFrame(void)
{
	r.curLayer = layerList[0];
	r_SetViewportFull();
	r_DrawColor(NULL);
}

static int layerCompFunc(const void* va, const void* vb)
{
	const sg_layer_t* a = *(sg_layer_t* const*)va;
	const sg_layer_t* b = *(sg_layer_t* const*)vb;
	if (a->layer < b->layer) return -1;
	if (a->layer > b->layer) return 1;
	if (a->subLayer < b->subLayer) return -1;
	return 1;
}

/* 64-bit hash of the command streams (frame elision) */
static uint64_t hashBytes(uint64_t h, const uint8_t* p, size_t n)
{
	const uint64_t m = 0x9E3779B97F4A7C15ull;
	size_t i = 0;
	for (; i + 8 <= n; i += 8) {
		uint64_t v;
		memcpy(&v, p + i, 8);
		h = (h ^ (v * m)) * 0xFF51AFD7ED558CCDull;
		h ^= h >> 29;
	}
	for (; i < n; i++) {
		h = (h ^ p[i]) * 0x100000001B3ull;
	}
	h ^= n;
	h *= 0xC4CEB9FE1A85EC53ull;
	h ^= h >> 32;
	return h;
}

/* Output of the batcher, read by js_render:
**   batches: per batch, 4 + 1 + maxTexUnits + 2 int32:
**     scissor x, y, w, h (GL convention), number of textures,
**     texture ids, first quad, number of quads
**   vertices: 4 per quad, 36 bytes each:
**     float x, y, u, v, r, g, b, a; uint16 texture slot, stack layer */
typedef struct {
	float x, y, u, v, r, g, b, a;
	uint16_t texSlot, stack;
} vertex_t;

static int32_t* batchBuf;
static size_t batchCap, numBatch;
static vertex_t* vertBuf;
static size_t vertCap, numQuad;
static int batchStride;

typedef struct {
	sg_viewport_t vp;          /* latched viewport */
	sg_viewport_t batchVp;
	sg_tex_t* nextTex;
	float tint[4];
	sg_tex_t* textures[64];
	int numTex;
	size_t firstQuad;          /* first quad of the current batch */
	bool usedIncomplete;
} batcher_t;

static void batchDispatch(batcher_t* b)
{
	if (numQuad == b->firstQuad) {
		b->numTex = 0;
		return;
	}
	if ((numBatch + 1) * batchStride > batchCap) {
		batchCap = batchCap ? batchCap * 2 : 4096;
		while ((numBatch + 1) * batchStride > batchCap) batchCap *= 2;
		batchBuf = realloc(batchBuf, batchCap * sizeof(int32_t));
	}
	int32_t* o = batchBuf + numBatch * batchStride;
	int virtualH = r_VirtualScreenHeight();
	o[0] = b->batchVp.x;
	o[1] = virtualH - b->batchVp.h - b->batchVp.y;
	o[2] = b->batchVp.w;
	o[3] = b->batchVp.h;
	o[4] = b->numTex;
	for (int i = 0; i < r.maxTexUnits; i++) {
		sg_tex_t* tex = i < b->numTex ? b->textures[i] : NULL;
		o[5 + i] = tex ? tex->id : 0;
		if (tex && tex->status != TEX_DONE) {
			b->usedIncomplete = true;
		}
	}
	o[5 + r.maxTexUnits] = (int32_t)b->firstQuad;
	o[6 + r.maxTexUnits] = (int32_t)(numQuad - b->firstQuad);
	numBatch++;
	b->firstQuad = numQuad;
	b->numTex = 0;
}

static void batchQuad(batcher_t* b, const cmdQuad_t* c, bool cull)
{
	const sg_viewport_t vp = b->vp;
	if (cull) {
		float minX = c->x[0], maxX = c->x[0], minY = c->y[0], maxY = c->y[0];
		for (int v = 1; v < 4; v++) {
			if (c->x[v] < minX) minX = c->x[v];
			if (c->x[v] > maxX) maxX = c->x[v];
			if (c->y[v] < minY) minY = c->y[v];
			if (c->y[v] > maxY) maxY = c->y[v];
		}
		if (!(minX < vp.w && maxX > 0.0f && minY < vp.h && maxY > 0.0f)) {
			return;
		}
	}
	if (numQuad != b->firstQuad && memcmp(&b->batchVp, &vp, sizeof(vp)) != 0) {
		batchDispatch(b);
	}
	b->batchVp = vp;
	int slot = -1;
	for (int i = 0; i < b->numTex; i++) {
		if (b->textures[i] == b->nextTex) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		if (b->numTex == r.maxTexUnits) {
			batchDispatch(b);
		}
		slot = b->numTex;
		b->textures[b->numTex++] = b->nextTex;
	}
	if ((numQuad + 1) * 4 > vertCap) {
		vertCap = vertCap ? vertCap * 2 : 65536;
		vertBuf = realloc(vertBuf, vertCap * sizeof(vertex_t));
	}
	vertex_t* q = vertBuf + numQuad * 4;
	for (int v = 0; v < 4; v++) {
		q[v].x = c->x[v] + vp.x;
		q[v].y = c->y[v] + vp.y;
		q[v].u = c->s[v];
		q[v].v = c->t[v];
		q[v].r = b->tint[0];
		q[v].g = b->tint[1];
		q[v].b = b->tint[2];
		q[v].a = b->tint[3];
		q[v].texSlot = (uint16_t)slot;
		q[v].stack = (uint16_t)c->stackLayer;
	}
	numQuad++;
}

static bool layerRender(sg_layer_t* l, bool cull)
{
	batcher_t b;
	memset(&b, 0, sizeof(b));
	b.tint[0] = b.tint[1] = b.tint[2] = b.tint[3] = 1.0f;
	b.firstQuad = numQuad;
	for (size_t off = 0; off < l->cursor;) {
		uint32_t cmd;
		memcpy(&cmd, l->cmd + off, sizeof(cmd));
		switch (cmd) {
		case CMD_VIEWPORT: {
			const cmdViewport_t* c = (const cmdViewport_t*)(l->cmd + off);
			b.vp = c->vp;
			off += sizeof(cmdViewport_t);
			break;
		}
		case CMD_BIND: {
			const cmdBind_t* c = (const cmdBind_t*)(l->cmd + off);
			b.nextTex = c->tex;
			off += sizeof(cmdBind_t);
			break;
		}
		case CMD_COLOR: {
			const cmdColor_t* c = (const cmdColor_t*)(l->cmd + off);
			memcpy(b.tint, c->col, sizeof(b.tint));
			off += sizeof(cmdColor_t);
			break;
		}
		case CMD_QUAD: {
			batchQuad(&b, (const cmdQuad_t*)(l->cmd + off), cull);
			off += sizeof(cmdQuad_t);
			break;
		}
		default:
			abort();
		}
	}
	batchDispatch(&b);
	return b.usedIncomplete;
}

static uint64_t lastFrameHash;
static bool elideFrames, inhibitElision;

static void drawLayerDebug(sg_layer_t** layerSort)
{
	static const float white[4] = { 1, 1, 1, 1 };
	size_t totalCmd = 0;
	char str[256];
	for (int l = 0; l < numLayer; l++) {
		totalCmd += layerSort[l]->numCmd;
		snprintf(str, sizeof(str), "%zu (%4d,%4d) [%2d]", layerSort[l]->numCmd, layerSort[l]->layer, layerSort[l]->subLayer, l);
		float w = (float)r_DrawStringWidth(16, F_FIXED, str);
		r_DrawColorDword(0x7F000000);
		r_DrawImage(NULL, (float)r_VirtualScreenWidth() - w, r_VirtualScreenHeight() - (l + 2) * 16.0f, w, 16, 0, 0, 1, 1, 0);
		r_DrawString(0, r_VirtualScreenHeight() - (l + 2) * 16.0f, F_RIGHT, 16, white, F_FIXED, str);
	}
	snprintf(str, sizeof(str), "%zu", totalCmd);
	float w = (float)r_DrawStringWidth(16, F_FIXED, str);
	r_DrawColorDword(0xAF000000);
	r_DrawImage(NULL, (float)r_VirtualScreenWidth() - w, r_VirtualScreenHeight() - 16.0f, w, 16, 0, 0, 1, 1, 0);
	r_DrawString(0, r_VirtualScreenHeight() - 16.0f, F_RIGHT, 16, white, F_FIXED, str);
}

void r_EndFrame(void)
{
	inhibitElision = false;
	sg_layer_t** layerSort = malloc(sizeof(sg_layer_t*) * numLayer);
	memcpy(layerSort, layerList, sizeof(sg_layer_t*) * numLayer);
	qsort(layerSort, numLayer, sizeof(sg_layer_t*), layerCompFunc);
	if (con_CvarInt("r_layerDebug")) {
		drawLayerDebug(layerSort);
	}
	bool wantElide = con_CvarInt("r_elideFrames") != 0;
	if (elideFrames != wantElide) {
		elideFrames = wantElide;
		lastFrameHash = 0;
	}
	uint64_t digest = 0;
	if (elideFrames) {
		digest = 0x84222325CBF29CE4ull;
		for (int l = 0; l < numLayer; l++) {
			uint64_t sub = hashBytes(0x27D4EB2F165667C5ull, layerSort[l]->cmd, layerSort[l]->cursor);
			digest = hashBytes(digest, (const uint8_t*)&sub, sizeof(sub));
		}
		/* The screen size is part of the frame (the native renderer
		** redraws on resize through its render target) */
		int dims[2] = { r_VirtualScreenWidth(), r_VirtualScreenHeight() };
		digest = hashBytes(digest, (const uint8_t*)dims, sizeof(dims));
		if (digest == 0) digest = 1;
	}
	bool elideDraw = lastFrameHash != 0 && lastFrameHash == digest;
	if (!elideDraw) {
		batchStride = 7 + r.maxTexUnits;
		numBatch = 0;
		numQuad = 0;
		bool cull = con_CvarInt("r_drawCull") != 0;
		for (int l = 0; l < numLayer; l++) {
			inhibitElision = layerRender(layerSort[l], cull) || inhibitElision;
		}
		js_render(batchBuf, (int)numBatch, vertBuf, (int)numQuad, r.clearColor);
		/* glClearColor is reset to black after presenting */
		r.clearColor[0] = r.clearColor[1] = r.clearColor[2] = 0.0f;
		r.clearColor[3] = 1.0f;
	}
	else {
		js_present_elided();
	}
	lastFrameHash = inhibitElision ? 0 : digest;
	for (int l = 0; l < numLayer; l++) {
		layerSort[l]->cursor = 0;
		layerSort[l]->numCmd = 0;
	}
	free(layerSort);
	r_PurgeShaders();
}

/* Forces the next frame to be drawn (window resized, context restored) */
void r_InvalidateFrame(void)
{
	lastFrameHash = 0;
}

/* ==================== Shaders (image handles) ==================== */

#define R_MAXSHADERS 65536
static sg_shader_t** shaderList;
static int numShader;

void r_PurgeShaders(void)
{
	for (int s = 0; s < numShader; s++) {
		sg_shader_t* sh = shaderList[s];
		if (sh && sh->refCount == 0 && (sh->tex->status == TEX_DONE || sh->tex->status == TEX_INIT)) {
			tex_Free(sh->tex);
			free(sh->name);
			free(sh);
			shaderList[s] = NULL;
		}
	}
}

static sg_shaderHnd_t* newHandle(sg_shader_t* sh)
{
	sg_shaderHnd_t* h = malloc(sizeof(sg_shaderHnd_t));
	h->sh = sh;
	sh->refCount++;
	return h;
}

void r_FreeShaderHandle(sg_shaderHnd_t* hnd)
{
	if (!hnd) return;
	sg_shader_t* sh = hnd->sh;
	sh->refCount--;
	if (sh->refCount == 0) {
		tex_AbortLoad(sh->tex);
	}
	free(hnd);
}

static int findFreeShaderSlot(bool first)
{
	int newId = -1;
	for (int s = 0; s < numShader; s++) {
		if (!shaderList[s]) {
			newId = s;
			if (first) break;
		}
	}
	if (newId == -1) {
		if (numShader == R_MAXSHADERS) {
			con_Warning("shader limit reached");
			return -1;
		}
		newId = numShader++;
	}
	return newId;
}

sg_shaderHnd_t* r_RegisterShader(const char* name, int flags)
{
	if (!name || !*name) {
		return NULL;
	}
	if (!shaderList) {
		shaderList = calloc(R_MAXSHADERS, sizeof(sg_shader_t*));
	}
	uint32_t nameHash = sg_StringHash(name, 0xFFFF);
	for (int s = 0; s < numShader; s++) {
		sg_shader_t* sh = shaderList[s];
		if (sh && sh->nameHash == nameHash && strcasecmp(name, sh->name) == 0 && sh->tex->flags == flags) {
			tex_ForceLoad(sh->tex);
			return newHandle(sh);
		}
	}
	int newId = findFreeShaderSlot(false);
	if (newId < 0) return NULL;
	sg_shader_t* sh = calloc(1, sizeof(sg_shader_t));
	sh->name = sg_strdup(name);
	sh->nameHash = nameHash;
	sh->flags = flags;
	sh->tex = tex_Create(name, flags);
	if (sh->tex->error) {
		con_Warning("couldn't load texture '%s'", name);
	}
	shaderList[newId] = sh;
	return newHandle(sh);
}

sg_shaderHnd_t* r_RegisterShaderFromImage(codec_image_t* img, int flags)
{
	if (!shaderList) {
		shaderList = calloc(R_MAXSHADERS, sizeof(sg_shader_t*));
	}
	int newId = findFreeShaderSlot(true);
	if (newId < 0) {
		codec_free(img);
		return NULL;
	}
	char name[32];
	snprintf(name, sizeof(name), "data:%d", newId);
	sg_shader_t* sh = calloc(1, sizeof(sg_shader_t));
	sh->name = sg_strdup(name);
	sh->nameHash = sg_StringHash(name, 0xFFFF);
	sh->flags = flags;
	sh->tex = tex_CreateFromImage(img, flags);
	shaderList[newId] = sh;
	return newHandle(sh);
}

int r_ShaderStackCount(sg_shaderHnd_t* hnd)
{
	if (!hnd || hnd->sh->tex->status != TEX_DONE) {
		return -1;
	}
	return hnd->sh->tex->stackLayers;
}

void r_GetShaderImageSize(sg_shaderHnd_t* hnd, int* width, int* height)
{
	if (hnd) {
		if (hnd->sh->tex->status < TEX_SIZE_KNOWN) {
			tex_ForceLoad(hnd->sh->tex);
		}
		*width = hnd->sh->tex->fileWidth;
		*height = hnd->sh->tex->fileHeight;
	}
	else {
		*width = 0;
		*height = 0;
	}
}

void r_SetShaderLoadingPriority(sg_shaderHnd_t* hnd, int pri)
{
	if (hnd && hnd->sh->tex->status != TEX_DONE) {
		hnd->sh->tex->loadPri = pri;
		js_tex_priority(hnd->sh->tex->id, pri);
	}
}

/* ==================== 2D drawing ==================== */

void r_SetClearColor(const float* col)
{
	memcpy(r.clearColor, col, sizeof(r.clearColor));
}

void r_SetDrawLayer(int layer, int subLayer)
{
	if (layer == r.curLayer->layer && subLayer == r.curLayer->subLayer) {
		return;
	}
	sg_layer_t* newCur = NULL;
	for (int l = 0; l < numLayer; l++) {
		if (layerList[l]->layer == layer && layerList[l]->subLayer == subLayer) {
			newCur = layerList[l];
			break;
		}
	}
	if (!newCur) {
		if (numLayer == layerListSize) {
			layerListSize <<= 1;
			layerList = realloc(layerList, sizeof(sg_layer_t*) * layerListSize);
		}
		newCur = layerList[numLayer++] = layerNew(layer, subLayer);
	}
	r.curLayer = newCur;
	layerSetViewport(r.curLayer, &r.curViewport);
}

void r_SetDrawSubLayer(int subLayer)
{
	r_SetDrawLayer(r.curLayer->layer, subLayer);
}

int r_GetDrawLayer(void)
{
	return r.curLayer->subLayer;
}

void r_SetViewport(int x, int y, int width, int height)
{
	if (height == 0) {
		width = r_VirtualScreenWidth();
		height = r_VirtualScreenHeight();
	}
	r.curViewport.x = x;
	r.curViewport.y = y;
	r.curViewport.w = width;
	r.curViewport.h = height;
	layerSetViewport(r.curLayer, &r.curViewport);
}

void r_SetViewportFull(void)
{
	r_SetViewport(0, 0, 0, 0);
}

void r_DrawColor(const float* col)
{
	if (col) {
		memcpy(r.drawColor, col, sizeof(r.drawColor));
	}
	else {
		r.drawColor[0] = r.drawColor[1] = r.drawColor[2] = r.drawColor[3] = 1.0f;
	}
}

void r_DrawColorDword(uint32_t col)
{
	r.drawColor[0] = ((col >> 16) & 0xFF) / 255.0f;
	r.drawColor[1] = ((col >> 8) & 0xFF) / 255.0f;
	r.drawColor[2] = (col & 0xFF) / 255.0f;
	r.drawColor[3] = (col >> 24) / 255.0f;
}

void r_GetDrawColor(float* col)
{
	memcpy(col, r.drawColor, sizeof(r.drawColor));
}

void r_DrawImageQuad(sg_shaderHnd_t* hnd, const float* xy, const float* uv, int stackLayer)
{
	if (hnd) {
		r_LayerBind(hnd->sh->tex);
		int maxLayer = hnd->sh->tex->stackLayers - 1;
		if (stackLayer > maxLayer) stackLayer = maxLayer;
		if (stackLayer < 0) stackLayer = 0;
	}
	else {
		r_LayerBind(r.whiteImage->sh->tex);
		stackLayer = 0;
	}
	r_LayerColor(r.drawColor);
	r_LayerQuad(uv[0], uv[1], xy[0], xy[1],
		uv[2], uv[3], xy[2], xy[3],
		uv[4], uv[5], xy[4], xy[5],
		uv[6], uv[7], xy[6], xy[7],
		stackLayer);
}

void r_DrawImage(sg_shaderHnd_t* hnd, float x, float y, float w, float h, float s1, float t1, float s2, float t2, int stackLayer)
{
	float xy[8] = { x, y, x + w, y, x + w, y + h, x, y + h };
	float uv[8] = { s1, t1, s2, t1, s2, t2, s1, t2 };
	r_DrawImageQuad(hnd, xy, uv, stackLayer);
}

static uint32_t* u32Buf;
static uint32_t* offBuf;
static size_t u32Cap;

static size_t decodeString(const char* str, bool wantOffsets)
{
	size_t len = strlen(str);
	if (len + 1 > u32Cap) {
		u32Cap = len + 1024;
		u32Buf = realloc(u32Buf, u32Cap * sizeof(uint32_t));
		offBuf = realloc(offBuf, u32Cap * sizeof(uint32_t));
	}
	return sg_DecodeUTF8(str, len, u32Buf, wantOffsets ? offBuf : NULL);
}

void r_DrawString(float x, float y, int align, int height, const float* col, int font, const char* str)
{
	size_t n = decodeString(str, false);
	if (font < 0 || font >= F_NUMFONTS) {
		font = F_FIXED;
	}
	if (col) {
		float tcol[4];
		memcpy(tcol, col, sizeof(tcol));
		font_Draw(font, x, y, align, height, tcol, u32Buf, n);
	}
	else {
		font_Draw(font, x, y, align, height, r.drawColor, u32Buf, n);
	}
}

int r_DrawStringWidth(int height, int font, const char* str)
{
	if (!*str) {
		return 0;
	}
	size_t n = decodeString(str, false);
	if (font < 0 || font >= F_NUMFONTS) {
		font = F_FIXED;
	}
	return font_StringWidth(font, height, u32Buf, n);
}

int r_DrawStringCursorIndex(int height, int font, const char* str, int curX, int curY)
{
	if (!*str) {
		return 0;
	}
	size_t n = decodeString(str, true);
	if (font < 0 || font >= F_NUMFONTS) {
		font = F_FIXED;
	}
	size_t index = font_StringCursorIndex(font, height, u32Buf, n, curX, curY);
	if (index < n) {
		return (int)offBuf[index];
	}
	return (int)strlen(str);
}

/* ==================== Virtual screen ==================== */

int r_VirtualScreenWidth(void)
{
	return r_VirtualMap(r.apiDpiAware ? r.fbW : r.winW);
}

int r_VirtualScreenHeight(void)
{
	return r_VirtualMap(r.apiDpiAware ? r.fbH : r.winH);
}

float r_VirtualScreenScaleFactor(void)
{
	if (r.apiDpiAware) {
		if (r.dpiScaleOverridePercent > 0) {
			return r.dpiScaleOverridePercent / 100.0f;
		}
		return r.dpiScale;
	}
	return 1.0f;
}

int r_VirtualMap(int properValue)
{
	if (r.apiDpiAware) {
		return properValue;
	}
	return (int)(properValue / r.dpiScale);
}

int r_VirtualUnmap(int mappedValue)
{
	if (r.apiDpiAware) {
		return mappedValue;
	}
	return (int)(mappedValue * r.dpiScale);
}
