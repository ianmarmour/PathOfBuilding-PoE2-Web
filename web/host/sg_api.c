/*
** The Lua API (ui_api.cpp). Functions, argument checks and error messages
** follow SimpleGraphic; see the API summary at the top of ui_api.cpp.
*/
#include "sg.h"
#include "lpobcompat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>
#include <errno.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include <zlib.h>

/* ==================== Callbacks ==================== */

static int l_SetCallback(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: SetCallback(name[, func])");
	ui_LAssert(L, lua_isstring(L, 1), "SetCallback() argument 1: expected string, got %s", luaL_typename(L, 1));
	lua_pushvalue(L, 1);
	if (n >= 2) {
		ui_LAssert(L, lua_isfunction(L, 2) || lua_isnil(L, 2), "SetCallback() argument 2: expected function or nil, got %s", luaL_typename(L, 2));
		lua_pushvalue(L, 2);
	}
	else {
		lua_pushnil(L);
	}
	lua_settable(L, lua_upvalueindex(1));
	return 0;
}

static int l_GetCallback(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: GetCallback(name)");
	ui_LAssert(L, lua_isstring(L, 1), "GetCallback() argument 1: expected string, got %s", luaL_typename(L, 1));
	lua_pushvalue(L, 1);
	lua_gettable(L, lua_upvalueindex(1));
	return 1;
}

static int l_SetMainObject(lua_State* L)
{
	int n = lua_gettop(L);
	lua_pushstring(L, "MainObject");
	if (n >= 1) {
		ui_LAssert(L, lua_istable(L, 1) || lua_isnil(L, 1), "SetMainObject() argument 1: expected table or nil, got %s", luaL_typename(L, 1));
		lua_pushvalue(L, 1);
	}
	else {
		lua_pushnil(L);
	}
	lua_settable(L, lua_upvalueindex(1));
	return 0;
}

/* ==================== Art handles ==================== */

typedef struct {
	codec_image_t* img;
} artHandle_t;

static uint8_t* readWholeFile(const char* path, size_t* len)
{
	FILE* f = fopen(path, "rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (n < 0) {
		fclose(f);
		return NULL;
	}
	uint8_t* buf = malloc(n ? n : 1);
	*len = fread(buf, 1, n, f);
	fclose(f);
	return buf;
}

static int l_NewArtHandle(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: NewArtHandle(fileName)");
	ui_LAssert(L, lua_isstring(L, 1), "NewArtHandle() argument 1: expected string, got %s", luaL_typename(L, 1));
	char* path = sg_PathJoin(ui.scriptWorkDir, lua_tostring(L, 1));
	size_t len;
	uint8_t* buf = readWholeFile(path, &len);
	if (!buf) {
		con_Warning("'%s' doesn't exist or cannot be opened", path);
		free(path);
		return 0;
	}
	codec_image_t* img = malloc(sizeof(codec_image_t));
	int rc = codec_load(buf, len, path, 0, img, NULL);
	free(buf);
	free(path);
	if (rc || (img->format != PIXFMT_RGB8 && img->format != PIXFMT_RGBA8)) {
		if (!rc) codec_free(img);
		free(img);
		return 0;
	}
	artHandle_t* art = lua_newuserdata(L, sizeof(artHandle_t));
	art->img = img;
	lua_pushvalue(L, lua_upvalueindex(1));
	lua_setmetatable(L, -2);
	return 1;
}

static artHandle_t* getArtHandle(lua_State* L, const char* method)
{
	ui_LAssert(L, ui_IsUserData(L, 1, "uiarthandlemeta"), "artHandle:%s() must be used on an image handle", method);
	artHandle_t* art = lua_touserdata(L, 1);
	lua_remove(L, 1);
	return art;
}

static int l_artHandleGC(lua_State* L)
{
	artHandle_t* art = getArtHandle(L, "__gc");
	if (art->img) {
		codec_free(art->img);
		free(art->img);
		art->img = NULL;
	}
	return 0;
}

static int l_artHandleSize(lua_State* L)
{
	artHandle_t* art = getArtHandle(L, "Size");
	lua_pushinteger(L, art->img ? art->img->width : 0);
	lua_pushinteger(L, art->img ? art->img->height : 0);
	return 2;
}

/* ==================== Image handles ==================== */

typedef struct {
	sg_shaderHnd_t* hnd;
} imgHandle_t;

static int l_NewImageHandle(lua_State* L)
{
	imgHandle_t* h = lua_newuserdata(L, sizeof(imgHandle_t));
	h->hnd = NULL;
	lua_pushvalue(L, lua_upvalueindex(1));
	lua_setmetatable(L, -2);
	return 1;
}

static imgHandle_t* getImgHandle(lua_State* L, const char* method, bool loaded)
{
	ui_LAssert(L, ui_IsUserData(L, 1, "uiimghandlemeta"), "imgHandle:%s() must be used on an image handle", method);
	imgHandle_t* h = lua_touserdata(L, 1);
	lua_remove(L, 1);
	if (loaded) {
		ui_LAssert(L, h->hnd != NULL, "imgHandle:%s(): image handle has no image loaded", method);
	}
	return h;
}

static int l_imgHandleGC(lua_State* L)
{
	imgHandle_t* h = getImgHandle(L, "__gc", false);
	r_FreeShaderHandle(h->hnd);
	h->hnd = NULL;
	return 0;
}

static int l_imgHandleLoad(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	imgHandle_t* h = getImgHandle(L, "Load", false);
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: imgHandle:Load(fileName[, flag1[, flag2...]])");
	ui_LAssert(L, lua_isstring(L, 1), "imgHandle:Load() argument 1: expected string, got %s", luaL_typename(L, 1));
	int flags = TF_NOMIPMAP;
	for (int f = 2; f <= n; f++) {
		if (!lua_isstring(L, f)) {
			continue;
		}
		const char* flag = lua_tostring(L, f);
		if (!strcmp(flag, "ASYNC")) {
			flags |= TF_ASYNC;
		}
		else if (!strcmp(flag, "CLAMP")) {
			flags |= TF_CLAMP;
		}
		else if (!strcmp(flag, "MIPMAP")) {
			flags &= ~TF_NOMIPMAP;
		}
		else if (!strcmp(flag, "NEAREST")) {
			flags |= TF_NEAREST;
		}
		else {
			ui_LAssert(L, 0, "imgHandle:Load(): unrecognised flag '%s'", flag);
		}
	}
	char* fileName = sg_PathJoin(ui.scriptWorkDir, lua_tostring(L, 1));
	r_FreeShaderHandle(h->hnd);
	h->hnd = r_RegisterShader(fileName, flags);
	free(fileName);
	return 0;
}

static int l_imgHandleUnload(lua_State* L)
{
	imgHandle_t* h = getImgHandle(L, "Unload", false);
	r_FreeShaderHandle(h->hnd);
	h->hnd = NULL;
	return 0;
}

static int l_imgHandleIsValid(lua_State* L)
{
	imgHandle_t* h = getImgHandle(L, "IsValid", false);
	lua_pushboolean(L, h->hnd != NULL);
	return 1;
}

static int l_imgHandleIsLoading(lua_State* L)
{
	imgHandle_t* h = getImgHandle(L, "IsLoading", true);
	int width, height;
	r_GetShaderImageSize(h->hnd, &width, &height);
	lua_pushboolean(L, width == 0);
	return 1;
}

static int l_imgHandleSetLoadingPriority(lua_State* L)
{
	imgHandle_t* h = getImgHandle(L, "SetLoadingPriority", true);
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: imgHandle:SetLoadingPriority(pri)");
	ui_LAssert(L, lua_isnumber(L, 1), "imgHandle:SetLoadingPriority() argument 1: expected number, got %s", luaL_typename(L, 1));
	r_SetShaderLoadingPriority(h->hnd, (int)lua_tointeger(L, 1));
	return 0;
}

static int l_imgHandleImageSize(lua_State* L)
{
	imgHandle_t* h = getImgHandle(L, "ImageSize", true);
	int width, height;
	r_GetShaderImageSize(h->hnd, &width, &height);
	lua_pushinteger(L, width);
	lua_pushinteger(L, height);
	return 2;
}

static int parseArtFlags(lua_State* L, int k, int n)
{
	int flags = TF_NOMIPMAP;
	for (int f = k; f <= n; f++) {
		if (!lua_isstring(L, f)) {
			continue;
		}
		const char* flag = lua_tostring(L, f);
		if (!strcmp(flag, "CLAMP")) {
			flags |= TF_CLAMP;
		}
		else if (!strcmp(flag, "MIPMAP")) {
			flags &= ~TF_NOMIPMAP;
		}
		else if (!strcmp(flag, "NEAREST")) {
			flags |= TF_NEAREST;
		}
		else {
			ui_LAssert(L, 0, "imgHandle:LoadArtRectangle(): unrecognised flag '%s'", flag);
		}
	}
	return flags;
}

static void checkArtNumber(lua_State* L, const char* fn, int k)
{
	ui_LAssert(L, lua_isnumber(L, k), "%s() argument %d: expected number, got %s", fn, k, luaL_typename(L, k));
}

static int l_imgHandleLoadArtRectangle(lua_State* L)
{
	imgHandle_t* h = getImgHandle(L, "LoadArtRectangle", false);
	const int n = lua_gettop(L);
	ui_LAssert(L, n >= 5, "Usage: imgHandle:LoadArtRectangle(art, x1, y1, x2, y2[, flag1[, flag2...]])");
	for (int k = 2; k <= 5; k++) checkArtNumber(L, "imgHandle::LoadArtRectangle", k);
	int x1 = (int)lua_tointeger(L, 2);
	int y1 = (int)lua_tointeger(L, 3);
	int x2 = (int)lua_tointeger(L, 4);
	int y2 = (int)lua_tointeger(L, 5);
	artHandle_t* art = getArtHandle(L, "LoadArtRectangle");
	if (x1 > x2) { int t = x1; x1 = x2; x2 = t; }
	if (y1 > y2) { int t = y1; y1 = y2; y2 = t; }
	codec_image_t* src = art->img;
	const int srcWidth = src->width, srcHeight = src->height;
	const int comp = src->format == PIXFMT_RGBA8 ? 4 : 3;
	ui_LAssert(L, x1 >= 0 && x2 <= srcWidth, "imgHandle:LoadArtRectangle(): X range %d to %d outside of the 0 to %d bounds", x1, x2, srcWidth);
	ui_LAssert(L, y1 >= 0 && y2 <= srcHeight, "imgHandle:LoadArtRectangle(): Y range %d to %d outside of the 0 to %d bounds", y1, y2, srcHeight);
	const int dstWidth = x2 - x1, dstHeight = y2 - y1;
	uint8_t* pixels = malloc((size_t)dstWidth * dstHeight * comp + 1);
	for (int row = 0; row < dstHeight; row++) {
		memcpy(pixels + (size_t)row * dstWidth * comp, src->data + ((size_t)(y1 + row) * srcWidth + x1) * comp, (size_t)dstWidth * comp);
	}
	codec_image_t dst;
	int rc = codec_from_raw(comp, dstWidth, dstHeight, pixels, &dst);
	free(pixels);
	const int flags = parseArtFlags(L, 5, n);
	r_FreeShaderHandle(h->hnd);
	h->hnd = rc ? NULL : r_RegisterShaderFromImage(&dst, flags);
	return 0;
}

static int l_imgHandleLoadArtArcBand(lua_State* L)
{
	imgHandle_t* h = getImgHandle(L, "LoadArtArcBand", false);
	const int n = lua_gettop(L);
	ui_LAssert(L, n >= 5, "Usage: imgHandle:LoadArtArcBand(art, xC, yC, rMin, rMax[, flag1[, flag2...]])");
	for (int k = 2; k <= 5; k++) checkArtNumber(L, "imgHandle::LoadArtArcBand", k);
	const int xC = (int)lua_tointeger(L, 2);
	const int yC = (int)lua_tointeger(L, 3);
	int rMin = (int)lua_tointeger(L, 4);
	int rMax = (int)lua_tointeger(L, 5);
	if (rMin > rMax) { int t = rMin; rMin = rMax; rMax = t; }
	const int x1 = xC - rMax;
	const int y1 = yC - rMax;
	artHandle_t* art = getArtHandle(L, "LoadArtArcBand");
	codec_image_t* src = art->img;
	const int srcWidth = src->width, srcHeight = src->height;
	const int comp = src->format == PIXFMT_RGBA8 ? 4 : 3;
	ui_LAssert(L, xC >= 0 && xC <= srcWidth, "imgHandle:LoadArtArcBand(): X origin %d outside of the 0 to %d bounds", xC, srcWidth);
	ui_LAssert(L, yC >= 0 && yC <= srcHeight, "imgHandle:LoadArtArcBand(): Y origin %d outside of the 0 to %d bounds", yC, srcHeight);
	ui_LAssert(L, x1 >= 0 && x1 <= srcWidth, "imgHandle:LoadArtArcBand(): X corner %d outside of the 0 to %d bounds", x1, srcWidth);
	ui_LAssert(L, y1 >= 0 && y1 <= srcHeight, "imgHandle:LoadArtArcBand(): Y corner %d outside of the 0 to %d bounds", y1, srcHeight);
	const int dstWidth = xC - x1, dstHeight = yC - y1;
	const int srcStride = srcWidth * comp, dstStride = dstWidth * comp;
	uint8_t* dstData = calloc((size_t)dstHeight * dstStride + 1, 1);
	const int rMinSq = (rMin * 2) * (rMin * 2), rMaxSq = (rMax * 2) * (rMax * 2);
	const int width = dstWidth * 2, height = dstHeight * 2;
	for (int row = 1; row < height; row += 2) {
		const int dy = height - row;
		int colLo = -1;
		for (int x = 1; x < width; x += 2) {
			const int dx = width - x;
			if (dx * dx + dy * dy <= rMaxSq) {
				colLo = x;
				break;
			}
		}
		if (colLo == -1) continue;
		int colHi = width;
		for (int x = colLo; x < width; x += 2) {
			const int dx = width - x;
			if (dx * dx + dy * dy < rMinSq) {
				colHi = x;
				break;
			}
		}
		const int xLo = colLo / 2, xHi = colHi / 2;
		if (xLo != xHi) {
			const int y = row / 2;
			memcpy(dstData + (size_t)y * dstStride + (size_t)xLo * comp,
				src->data + (size_t)(y1 + y) * srcStride + (size_t)(x1 + xLo) * comp,
				(size_t)(xHi - xLo) * comp);
		}
	}
	codec_image_t dst;
	int rc = codec_from_raw(comp, dstWidth, dstHeight, dstData, &dst);
	free(dstData);
	const int flags = parseArtFlags(L, 5, n);
	r_FreeShaderHandle(h->hnd);
	h->hnd = rc ? NULL : r_RegisterShaderFromImage(&dst, flags);
	return 0;
}

/* ==================== Rendering ==================== */

static int l_RenderInit(lua_State* L)
{
	int n = lua_gettop(L);
	bool dpiAware = false;
	for (int i = 1; i <= n; ++i) {
		ui_LAssert(L, lua_isstring(L, i), "RenderInit() argument %d: expected string, got %s", i, luaL_typename(L, i));
		if (strcmp(lua_tostring(L, i), "DPI_AWARE") == 0) {
			dpiAware = true;
		}
	}
	ui_RenderInit(dpiAware);
	return 0;
}

static int l_GetScreenSize(lua_State* L)
{
	lua_pushinteger(L, r_VirtualScreenWidth());
	lua_pushinteger(L, r_VirtualScreenHeight());
	return 2;
}

static int l_GetScreenScale(lua_State* L)
{
	lua_pushnumber(L, r_VirtualScreenScaleFactor());
	return 1;
}

static int l_SetClearColor(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 3, "Usage: SetClearColor(red, green, blue[, alpha])");
	float color[4];
	for (int i = 1; i <= 3; i++) {
		ui_LAssert(L, lua_isnumber(L, i), "SetClearColor() argument %d: expected number, got %s", i, luaL_typename(L, i));
		color[i - 1] = (float)lua_tonumber(L, i);
	}
	if (n >= 4 && !lua_isnil(L, 4)) {
		ui_LAssert(L, lua_isnumber(L, 4), "SetClearColor() argument 4: expected number or nil, got %s", luaL_typename(L, 4));
		color[3] = (float)lua_tonumber(L, 4);
	}
	else {
		color[3] = 1.0f;
	}
	r_SetClearColor(color);
	return 0;
}

static int l_SetDrawLayer(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	ui_LAssert(L, ui.renderEnable, "SetDrawLayer() called outside of OnFrame");
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: SetDrawLayer({layer|nil}[, subLayer])");
	ui_LAssert(L, lua_isnumber(L, 1) || lua_isnil(L, 1), "SetDrawLayer() argument 1: expected number or nil, got %s", luaL_typename(L, 1));
	if (n >= 2) {
		ui_LAssert(L, lua_isnumber(L, 2), "SetDrawLayer() argument 2: expected number, got %s", luaL_typename(L, 2));
	}
	if (lua_isnil(L, 1)) {
		ui_LAssert(L, n >= 2, "SetDrawLayer(): must provide subLayer if layer is nil");
		r_SetDrawSubLayer((int)lua_tointeger(L, 2));
	}
	else if (n >= 2) {
		r_SetDrawLayer((int)lua_tointeger(L, 1), (int)lua_tointeger(L, 2));
	}
	else {
		r_SetDrawLayer((int)lua_tointeger(L, 1), 0);
	}
	return 0;
}

static int l_GetDrawLayer(lua_State* L)
{
	lua_pushinteger(L, r_GetDrawLayer());
	return 1;
}

static int l_SetViewport(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	ui_LAssert(L, ui.renderEnable, "SetViewport() called outside of OnFrame");
	int n = lua_gettop(L);
	const float dpiScale = r_VirtualScreenScaleFactor();
	if (n) {
		ui_LAssert(L, n >= 4, "Usage: SetViewport([x, y, width, height])");
		for (int i = 1; i <= 4; i++) {
			ui_LAssert(L, lua_isnumber(L, i), "SetViewport() argument %d: expected number, got %s", i, luaL_typename(L, i));
		}
		int vpX = (int)lround(lua_tonumber(L, 1) * dpiScale);
		int vpY = (int)lround(lua_tonumber(L, 2) * dpiScale);
		int vpWidth = (int)ceil(lua_tonumber(L, 3) * dpiScale);
		int vpHeight = (int)ceil(lua_tonumber(L, 4) * dpiScale);
		r_SetViewport(vpX, vpY, vpWidth, vpHeight);
	}
	else {
		r_SetViewportFull();
	}
	return 0;
}

static int l_SetDrawColor(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	ui_LAssert(L, ui.renderEnable, "SetDrawColor() called outside of OnFrame");
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: SetDrawColor(red, green, blue[, alpha]) or SetDrawColor(escapeStr)");
	float color[4];
	if (lua_type(L, 1) == LUA_TSTRING) {
		const char* str = lua_tostring(L, 1);
		int len = sg_IsColorEscape(str);
		ui_LAssert(L, len, "SetDrawColor() argument 1: invalid color escape sequence");
		sg_ReadColorEscape(str, len, color);
		color[3] = 1.0f;
	}
	else {
		ui_LAssert(L, n >= 3, "Usage: SetDrawColor(red, green, blue[, alpha]) or SetDrawColor(escapeStr)");
		for (int i = 1; i <= 3; i++) {
			int isnum;
			lua_Number val = lua_tonumberx(L, i, &isnum);
			if (!isnum) {
				ui_LAssert(L, 0, "SetDrawColor() argument %d: expected number, got %s", i, luaL_typename(L, i));
			}
			color[i - 1] = (float)val;
		}
		if (n >= 4 && !lua_isnil(L, 4)) {
			int isnum;
			lua_Number val = lua_tonumberx(L, 4, &isnum);
			if (!isnum) {
				ui_LAssert(L, 0, "SetDrawColor() argument 4: expected number or nil, got %s", luaL_typename(L, 4));
			}
			color[3] = (float)val;
		}
		else {
			color[3] = 1.0f;
		}
	}
	r_DrawColor(color);
	r_GetDrawColor(ui.lastColor);
	return 0;
}

static int l_GetDrawColor(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	for (int i = 0; i < 4; i++) {
		lua_pushnumber(L, ui.lastColor[i]);
	}
	return 4;
}

static int l_DrawImage(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	ui_LAssert(L, ui.renderEnable, "DrawImage() called outside of OnFrame");
	int n = lua_gettop(L);
	const char* usage = "Usage: DrawImage({imgHandle|nil}, left, top, width, height[, tcLeft, tcTop, tcRight, tcBottom][, stackIdx])";
	ui_LAssert(L, n >= 5, usage);
	if (!lua_isnil(L, 1) && !ui_IsUserData(L, 1, "uiimghandlemeta")) {
		ui_LAssert(L, 0, "DrawImage() argument 1: expected image handle or nil, got %s", luaL_typename(L, 1));
	}
	bool hasUV, hasStack;
	switch (n) {
	case 5: hasUV = false; hasStack = false; break;
	case 6: hasUV = false; hasStack = true; break;
	case 9: hasUV = true; hasStack = false; break;
	case 10: hasUV = true; hasStack = true; break;
	default: ui_LAssert(L, 0, usage); return 0;
	}
	sg_shaderHnd_t* hnd = NULL;
	if (!lua_isnil(L, 1)) {
		imgHandle_t* h = lua_touserdata(L, 1);
		ui_LAssert(L, h->hnd != NULL, "DrawImage(): image handle has no image loaded");
		hnd = h->hnd;
	}
	float xys[4], uvs[4] = { 0, 0, 1, 1 };
	const float dpiScale = r_VirtualScreenScaleFactor();
	int k = 2;
	for (int i = k; i < k + 4; i++) {
		int isNum;
		lua_Number val = lua_tonumberx(L, i, &isNum);
		if (!isNum) {
			ui_LAssert(L, 0, "DrawImage() argument %d: expected number, got %s", i, luaL_typename(L, i));
		}
		xys[i - k] = (float)val * dpiScale;
	}
	k += 4;
	if (hasUV) {
		for (int i = k; i < k + 4; i++) {
			int isNum;
			lua_Number val = lua_tonumberx(L, i, &isNum);
			if (!isNum) {
				ui_LAssert(L, 0, "DrawImage() argument %d: expected number, got %s", i, luaL_typename(L, i));
			}
			uvs[i - k] = (float)val;
		}
		k += 4;
	}
	int stackLayer = 0;
	if (hasStack) {
		int isInt;
		int val = (int)lua_tointegerx(L, k, &isInt);
		if (!isInt) {
			ui_LAssert(L, 0, "DrawImage() argument %d: expected integer, got %s", k, luaL_typename(L, k));
		}
		ui_LAssert(L, val > 0, "DrawImage() argument %d: expected positive integer, got %d", k, val);
		int maxStack = r_ShaderStackCount(hnd);
		if (maxStack >= 0) {
			ui_LAssert(L, val <= maxStack, "DrawImage() argument %d: expected valid stack index <= %d, got %d", k, maxStack, val);
		}
		stackLayer = val - 1;
	}
	r_DrawImage(hnd, xys[0], xys[1], xys[2], xys[3], uvs[0], uvs[1], uvs[2], uvs[3], stackLayer);
	return 0;
}

static int l_DrawImageQuad(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	ui_LAssert(L, ui.renderEnable, "DrawImageQuad() called outside of OnFrame");
	int n = lua_gettop(L);
	const char* usage = "Usage: DrawImageQuad({imgHandle|nil}, x1, y1, x2, y2, x3, y3, x4, y4[, s1, t1, s2, t2, s3, t3, s4, t4][, stackIdx])";
	ui_LAssert(L, n >= 9, usage);
	if (!lua_isnil(L, 1) && !ui_IsUserData(L, 1, "uiimghandlemeta")) {
		ui_LAssert(L, 0, "DrawImageQuad() argument 1: expected image handle or nil, got %s", luaL_typename(L, 1));
	}
	bool hasUV, hasStack;
	switch (n) {
	case 9: hasUV = false; hasStack = false; break;
	case 10: hasUV = false; hasStack = true; break;
	case 17: hasUV = true; hasStack = false; break;
	case 18: hasUV = true; hasStack = true; break;
	default: ui_LAssert(L, 0, usage); return 0;
	}
	sg_shaderHnd_t* hnd = NULL;
	if (!lua_isnil(L, 1)) {
		imgHandle_t* h = lua_touserdata(L, 1);
		ui_LAssert(L, h->hnd != NULL, "DrawImageQuad(): image handle has no image loaded");
		hnd = h->hnd;
	}
	float xys[8], uvs[8] = { 0, 0, 1, 0, 1, 1, 0, 1 };
	const float dpiScale = r_VirtualScreenScaleFactor();
	int k = 2;
	for (int i = k; i < k + 8; i++) {
		int isNum;
		lua_Number val = lua_tonumberx(L, i, &isNum);
		if (!isNum) {
			ui_LAssert(L, 0, "DrawImageQuad() argument %d: expected number, got %s", i, luaL_typename(L, i));
		}
		xys[i - k] = (float)val * dpiScale;
	}
	k += 8;
	if (hasUV) {
		for (int i = k; i < k + 8; i++) {
			int isNum;
			lua_Number val = lua_tonumberx(L, i, &isNum);
			if (!isNum) {
				ui_LAssert(L, 0, "DrawImageQuad() argument %d: expected number, got %s", i, luaL_typename(L, i));
			}
			uvs[i - k] = (float)val;
		}
		k += 8;
	}
	int stackLayer = 0;
	if (hasStack) {
		int isInt;
		int val = (int)lua_tointegerx(L, k, &isInt);
		if (!isInt) {
			ui_LAssert(L, 0, "DrawImageQuad() argument %d: expected integer, got %s", k, luaL_typename(L, k));
		}
		ui_LAssert(L, val > 0, "DrawImageQuad() argument %d: expected positive integer, got %d", k, val);
		int maxStack = r_ShaderStackCount(hnd);
		if (maxStack >= 0) {
			ui_LAssert(L, val <= maxStack, "DrawImageQuad() argument %d: expected valid stack index <= %d, got %d", k, maxStack, val);
		}
		stackLayer = val - 1;
	}
	r_DrawImageQuad(hnd, xys, uvs, stackLayer);
	return 0;
}

static const char* const alignMap[] = { "LEFT", "CENTER", "RIGHT", "CENTER_X", "RIGHT_X", NULL };
static const char* const fontMap[] = { "FIXED", "VAR", "VAR BOLD", "FONTIN SC", "FONTIN SC ITALIC", "FONTIN", "FONTIN ITALIC", NULL };

static int scaledFontHeight(lua_Number logicalHeight, float dpiScale)
{
	int scaledHeight = (int)lround(logicalHeight * dpiScale);
	if (scaledHeight <= 1) {
		return 1;
	}
	return (scaledHeight + 1) & ~1;
}

static int l_DrawString(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	ui_LAssert(L, ui.renderEnable, "DrawString() called outside of OnFrame");
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 6, "Usage: DrawString(left, top, align, height, font, text)");
	ui_LAssert(L, lua_isnumber(L, 1), "DrawString() argument 1: expected number, got %s", luaL_typename(L, 1));
	ui_LAssert(L, lua_isnumber(L, 2), "DrawString() argument 2: expected number, got %s", luaL_typename(L, 2));
	ui_LAssert(L, lua_isstring(L, 3) || lua_isnil(L, 3), "DrawString() argument 3: expected string or nil, got %s", luaL_typename(L, 3));
	ui_LAssert(L, lua_isnumber(L, 4), "DrawString() argument 4: expected number, got %s", luaL_typename(L, 4));
	ui_LAssert(L, lua_isstring(L, 5), "DrawString() argument 5: expected string, got %s", luaL_typename(L, 5));
	ui_LAssert(L, lua_isstring(L, 6), "DrawString() argument 6: expected string, got %s", luaL_typename(L, 6));
	const float dpiScale = r_VirtualScreenScaleFactor();
	const float left = (float)(lua_tonumber(L, 1) * dpiScale);
	const float top = (float)(lua_tonumber(L, 2) * dpiScale);
	int scaledHeight = scaledFontHeight(lua_tonumber(L, 4), dpiScale);
	int align = luaL_checkoption(L, 3, "LEFT", alignMap);
	int font = luaL_checkoption(L, 5, "FIXED", fontMap);
	r_DrawString(left, top, align, scaledHeight, NULL, font, lua_tostring(L, 6));
	r_GetDrawColor(ui.lastColor);
	return 0;
}

static int l_DrawStringWidth(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 3, "Usage: DrawStringWidth(height, font, text)");
	ui_LAssert(L, lua_isnumber(L, 1), "DrawStringWidth() argument 1: expected number, got %s", luaL_typename(L, 1));
	ui_LAssert(L, lua_isstring(L, 2), "DrawStringWidth() argument 2: expected string, got %s", luaL_typename(L, 2));
	ui_LAssert(L, lua_isstring(L, 3), "DrawStringWidth() argument 3: expected string, got %s", luaL_typename(L, 3));
	const float dpiScale = r_VirtualScreenScaleFactor();
	int scaledHeight = scaledFontHeight(lua_tonumber(L, 1), dpiScale);
	double physicalWidth = r_DrawStringWidth(scaledHeight, luaL_checkoption(L, 2, "FIXED", fontMap), lua_tostring(L, 3));
	lua_pushnumber(L, physicalWidth / dpiScale);
	return 1;
}

static int l_DrawStringCursorIndex(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	int n = lua_gettop(L);
	const float dpiScale = r_VirtualScreenScaleFactor();
	ui_LAssert(L, n >= 5, "Usage: DrawStringCursorIndex(height, font, text, cursorX, cursorY)");
	ui_LAssert(L, lua_isnumber(L, 1), "DrawStringCursorIndex() argument 1: expected number, got %s", luaL_typename(L, 1));
	ui_LAssert(L, lua_isstring(L, 2), "DrawStringCursorIndex() argument 2: expected string, got %s", luaL_typename(L, 2));
	ui_LAssert(L, lua_isstring(L, 3), "DrawStringCursorIndex() argument 3: expected string, got %s", luaL_typename(L, 3));
	ui_LAssert(L, lua_isnumber(L, 4), "DrawStringCursorIndex() argument 4: expected number, got %s", luaL_typename(L, 4));
	ui_LAssert(L, lua_isnumber(L, 5), "DrawStringCursorIndex() argument 5: expected number, got %s", luaL_typename(L, 5));
	int scaledHeight = scaledFontHeight(lua_tonumber(L, 1), dpiScale);
	const int scaledCursorX = (int)lround(lua_tonumber(L, 4) * dpiScale);
	const int scaledCursorY = (int)lround(lua_tonumber(L, 5) * dpiScale);
	lua_pushinteger(L, r_DrawStringCursorIndex(scaledHeight, luaL_checkoption(L, 2, "FIXED", fontMap), lua_tostring(L, 3), scaledCursorX, scaledCursorY) + 1);
	return 1;
}

static int l_SetDPIScaleOverridePercent(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: SetDPIScaleOverridePercent(percent)");
	ui_LAssert(L, lua_isnumber(L, 1), "SetDPIScaleOverridePercent() argument 1: expected number, got %s", luaL_typename(L, 1));
	r.dpiScaleOverridePercent = (int)lua_tointeger(L, 1);
	return 0;
}

static int l_GetDPIScaleOverridePercent(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	lua_pushinteger(L, r.dpiScaleOverridePercent);
	return 1;
}

static int l_StripEscapes(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: StripEscapes(string)");
	ui_LAssert(L, lua_isstring(L, 1), "StripEscapes() argument 1: expected string, got %s", luaL_typename(L, 1));
	const char* str = lua_tostring(L, 1);
	char* strip = malloc(strlen(str) + 1);
	char* p = strip;
	while (*str) {
		int esclen = sg_IsColorEscape(str);
		if (esclen) {
			str += esclen;
		}
		else {
			*(p++) = *(str++);
		}
	}
	*p = 0;
	lua_pushstring(L, strip);
	free(strip);
	return 1;
}

static int l_GetAsyncCount(lua_State* L)
{
	ui_LAssert(L, ui.rendererReady, "Renderer is not initialised");
	lua_pushinteger(L, tex_AsyncCount());
	return 1;
}

/* ==================== Search handles ==================== */

typedef struct {
	char* name;
	bool isDir;
	double size;
	double modified;
} findEntry_t;

typedef struct {
	findEntry_t* entries;
	int num, pos;
	bool valid;
	bool dirOnly;
} searchHandle_t;

/* Case-insensitive glob match with * and ?, as SimpleGraphic's GlobMatch */
static bool globMatch(const char* pat, const char* str)
{
	const char* starPat = NULL;
	const char* starStr = NULL;
	while (*str) {
		if (*pat == '*') {
			starPat = ++pat;
			starStr = str;
		}
		else if (*pat == '?' || tolower((unsigned char)*pat) == tolower((unsigned char)*str)) {
			if (*pat == '?') {
				/* ? matches one codepoint */
				unsigned char c = (unsigned char)*str;
				int len = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
				for (int i = 1; i < len && str[1]; i++) str++;
			}
			pat++;
			str++;
		}
		else if (starPat) {
			pat = starPat;
			str = ++starStr;
		}
		else {
			return false;
		}
	}
	while (*pat == '*') pat++;
	return !*pat;
}

static int compareEntries(const void* a, const void* b)
{
	return strcasecmp(((const findEntry_t*)a)->name, ((const findEntry_t*)b)->name);
}

static int l_NewFileSearch(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: NewFileSearch(spec[, findDirectories])");
	ui_LAssert(L, lua_isstring(L, 1), "NewFileSearch() argument 1: expected string, got %s", luaL_typename(L, 1));
	bool dirOnly = lua_toboolean(L, 2) != 0;
	char* spec = sg_strdup(lua_tostring(L, 1));
	for (char* c = spec; *c; c++) {
		if (*c == '\\') *c = '/';
	}
	char* slash = strrchr(spec, '/');
	const char* pattern;
	const char* dir;
	if (slash) {
		*slash = 0;
		dir = slash == spec ? "/" : spec;
		pattern = slash + 1;
	}
	else {
		dir = ".";
		pattern = spec;
	}
	bool all = strcmp(pattern, "*") == 0 || strcmp(pattern, "*.*") == 0;
	DIR* d = opendir(dir);
	if (!d) {
		free(spec);
		return 0;
	}
	searchHandle_t* sh = lua_newuserdata(L, sizeof(searchHandle_t));
	memset(sh, 0, sizeof(*sh));
	sh->dirOnly = dirOnly;
	int cap = 0;
	struct dirent* de;
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		if (!all && !globMatch(pattern, de->d_name)) continue;
		char* full = sg_PathJoin(dir, de->d_name);
		struct stat st;
		bool ok = stat(full, &st) == 0;
		free(full);
		if (!ok) continue;
		bool isDir = S_ISDIR(st.st_mode);
		if (isDir != dirOnly) continue;
		if (sh->num == cap) {
			cap = cap ? cap * 2 : 16;
			sh->entries = realloc(sh->entries, sizeof(findEntry_t) * cap);
		}
		findEntry_t* e = &sh->entries[sh->num++];
		e->name = sg_strdup(de->d_name);
		e->isDir = isDir;
		e->size = isDir ? 0 : (double)st.st_size;
		/* As std::filesystem's last_write_time on Windows: 100 ns ticks since 1601 */
		e->modified = ((double)st.st_mtim.tv_sec + 11644473600.0) * 1e7 + st.st_mtim.tv_nsec / 100;
	}
	closedir(d);
	free(spec);
	if (sh->num == 0) {
		free(sh->entries);
		sh->entries = NULL;
		return 0;
	}
	qsort(sh->entries, sh->num, sizeof(findEntry_t), compareEntries);
	sh->valid = true;
	lua_pushvalue(L, lua_upvalueindex(1));
	lua_setmetatable(L, -2);
	return 1;
}

static searchHandle_t* getSearchHandle(lua_State* L, const char* method, bool valid)
{
	ui_LAssert(L, ui_IsUserData(L, 1, "uisearchhandlemeta"), "searchHandle:%s() must be used on a search handle", method);
	searchHandle_t* sh = lua_touserdata(L, 1);
	lua_remove(L, 1);
	if (valid) {
		ui_LAssert(L, sh->valid, "searchHandle:%s(): search handle is no longer valid (ran out of files to find)", method);
	}
	return sh;
}

static void freeSearch(searchHandle_t* sh)
{
	for (int i = 0; i < sh->num; i++) free(sh->entries[i].name);
	free(sh->entries);
	sh->entries = NULL;
	sh->num = 0;
	sh->valid = false;
}

static int l_searchHandleGC(lua_State* L)
{
	freeSearch(getSearchHandle(L, "__gc", false));
	return 0;
}

static int l_searchHandleNextFile(lua_State* L)
{
	searchHandle_t* sh = getSearchHandle(L, "NextFile", true);
	if (++sh->pos >= sh->num) {
		freeSearch(sh);
		return 0;
	}
	lua_pushboolean(L, 1);
	return 1;
}

static int l_searchHandleGetFileName(lua_State* L)
{
	searchHandle_t* sh = getSearchHandle(L, "GetFileName", true);
	lua_pushstring(L, sh->entries[sh->pos].name);
	return 1;
}

static int l_searchHandleGetFileSize(lua_State* L)
{
	searchHandle_t* sh = getSearchHandle(L, "GetFileSize", true);
	lua_pushnumber(L, sh->entries[sh->pos].size);
	return 1;
}

static int l_searchHandleGetFileModifiedTime(lua_State* L)
{
	searchHandle_t* sh = getSearchHandle(L, "GetFileModifiedTime", true);
	lua_pushnumber(L, sh->entries[sh->pos].modified);
	return 1;
}

/* ==================== General functions ==================== */

static int l_GetCloudProvider(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: GetCloudProvider(path)");
	ui_LAssert(L, lua_isstring(L, 1), "GetCloudProvider() argument 1: expected string, got %s", luaL_typename(L, 1));
	return 0;
}

static int l_SetWindowTitle(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: SetWindowTitle(title)");
	ui_LAssert(L, lua_isstring(L, 1), "SetWindowTitle() argument 1: expected string, got %s", luaL_typename(L, 1));
	js_set_title(lua_tostring(L, 1));
	return 0;
}

static int l_GetCursorPos(lua_State* L)
{
	const float dpiScale = r_VirtualScreenScaleFactor();
	lua_pushinteger(L, (lua_Integer)lround(r_VirtualMap(ui.cursorX) / dpiScale));
	lua_pushinteger(L, (lua_Integer)lround(r_VirtualMap(ui.cursorY) / dpiScale));
	return 2;
}

static int l_SetCursorPos(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 2, "Usage: SetCursorPos(x, y)");
	ui_LAssert(L, lua_isnumber(L, 1), "SetCursorPos() argument 1: expected number, got %s", luaL_typename(L, 1));
	ui_LAssert(L, lua_isnumber(L, 2), "SetCursorPos() argument 2: expected number, got %s", luaL_typename(L, 2));
	/* Browsers do not let pages move the pointer */
	return 0;
}

static int l_ShowCursor(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: ShowCursor(doShow)");
	return 0;
}

static int l_IsKeyDown(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: IsKeyDown(keyName)");
	ui_LAssert(L, lua_isstring(L, 1), "IsKeyDown() argument 1: expected string, got %s", luaL_typename(L, 1));
	size_t len;
	const char* kname = lua_tolstring(L, 1, &len);
	ui_LAssert(L, len >= 1, "IsKeyDown() argument 1: string is empty", 1);
	int key = ui_KeyForName(kname);
	ui_LAssert(L, key, "IsKeyDown(): unrecognised key name");
	lua_pushboolean(L, sys_IsKeyDown(key));
	return 1;
}

static int l_Copy(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: Copy(string)");
	ui_LAssert(L, lua_isstring(L, 1), "Copy() argument 1: expected string, got %s", luaL_typename(L, 1));
	js_clipboard_copy(lua_tostring(L, 1));
	return 0;
}

static int l_Paste(lua_State* L)
{
	char* data = js_clipboard_paste();
	if (data) {
		lua_pushstring(L, data);
		free(data);
		return 1;
	}
	return 0;
}

static int l_Deflate(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: Deflate(string, [isGzip])");
	ui_LAssert(L, lua_isstring(L, 1), "Deflate() argument 1: expected string, got %s", luaL_typename(L, 1));
	ui_LAssert(L, lua_isboolean(L, 2) || lua_isnil(L, 2) || lua_isnone(L, 2), "Deflate() argument 2: expected boolean or nil, got %s", luaL_typename(L, 2));
	bool isGzip = lua_toboolean(L, 2);
	z_stream z;
	memset(&z, 0, sizeof(z));
	deflateInit2(&z, Z_BEST_COMPRESSION, Z_DEFLATED, MAX_WBITS + (isGzip ? 16 : 0), 8, Z_DEFAULT_STRATEGY);
	size_t inLen;
	const char* in = lua_tolstring(L, 1, &inLen);
	const size_t maxLen = (size_t)128 << 20;
	if (inLen > maxLen) {
		deflateEnd(&z);
		lua_pushnil(L);
		lua_pushstring(L, "Input larger than 128 MiB");
		return 2;
	}
	uLong outSz = deflateBound(&z, (uLong)inLen);
	if (outSz > maxLen) outSz = maxLen;
	uint8_t* out = malloc(outSz ? outSz : 1);
	z.next_in = (Bytef*)in;
	z.avail_in = (uInt)inLen;
	z.next_out = out;
	z.avail_out = (uInt)outSz;
	int err = deflate(&z, Z_FINISH);
	deflateEnd(&z);
	if (err == Z_STREAM_END) {
		lua_pushlstring(L, (const char*)out, z.total_out);
		free(out);
		return 1;
	}
	free(out);
	lua_pushnil(L);
	lua_pushstring(L, zError(err));
	return 2;
}

static int l_Inflate(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: Inflate(string)");
	ui_LAssert(L, lua_isstring(L, 1), "Inflate() argument 1: expected string, got %s", luaL_typename(L, 1));
	size_t inLen;
	const char* in = lua_tolstring(L, 1, &inLen);
	const size_t maxLen = (size_t)128 << 20;
	if (inLen > maxLen) {
		lua_pushnil(L);
		lua_pushstring(L, "Input larger than 128 MiB");
	}
	uInt outSz = (uInt)(inLen * 4);
	uint8_t* out = malloc(outSz ? outSz : 1);
	z_stream z;
	memset(&z, 0, sizeof(z));
	z.next_in = (Bytef*)in;
	z.avail_in = (uInt)inLen;
	z.next_out = out;
	z.avail_out = outSz;
	inflateInit2(&z, MAX_WBITS + 32);
	int err;
	while ((err = inflate(&z, Z_NO_FLUSH)) == Z_OK) {
		if (z.avail_out == 0) {
			if (outSz > maxLen) {
				break;
			}
			uInt newSz = outSz * 2;
			out = realloc(out, newSz);
			z.next_out = out + outSz;
			z.avail_out = outSz;
			outSz = newSz;
		}
	}
	inflateEnd(&z);
	if (err == Z_STREAM_END) {
		lua_pushlstring(L, (const char*)out, z.total_out);
		free(out);
		return 1;
	}
	free(out);
	lua_pushnil(L);
	lua_pushstring(L, zError(err));
	return 2;
}

static int l_GetTime(lua_State* L)
{
	lua_pushinteger(L, sys_GetTime());
	return 1;
}

static int pushPath(lua_State* L, const char* path)
{
	lua_pushstring(L, path);
	lua_pushstring(L, path);
	return 2;
}

static int l_GetScriptPath(lua_State* L)
{
	return pushPath(L, ui.scriptPath);
}

static int l_GetRuntimePath(lua_State* L)
{
	return pushPath(L, ui.runtimePath);
}

static int l_GetUserPath(lua_State* L)
{
	if (!ui.userPath) {
		lua_pushnil(L);
		lua_pushnil(L);
		return 2;
	}
	return pushPath(L, ui.userPath);
}

static int l_MakeDir(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: MakeDir(path)");
	ui_LAssert(L, lua_isstring(L, 1), "MakeDir() argument 1: expected string, got %s", luaL_typename(L, 1));
	const char* path = lua_tostring(L, 1);
	if (mkdir(path, 0777) != 0) {
		int e = errno;
		struct stat st;
		lua_pushnil(L);
		/* std::filesystem::create_directory reports an existing directory
		** as "not created" without an error */
		lua_pushstring(L, (e == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode)) ? "No error" : strerror(e));
		return 2;
	}
	ui_SetFsDirty();
	lua_pushboolean(L, 1);
	return 1;
}

static int removeAll(const char* path)
{
	struct stat st;
	if (lstat(path, &st) != 0) return -1;
	if (S_ISDIR(st.st_mode)) {
		DIR* d = opendir(path);
		if (d) {
			struct dirent* de;
			while ((de = readdir(d))) {
				if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
				char* child = sg_PathJoin(path, de->d_name);
				removeAll(child);
				free(child);
			}
			closedir(d);
		}
		return rmdir(path);
	}
	return unlink(path);
}

static int l_RemoveDir(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: l_RemoveDir(path, recurse)");
	ui_LAssert(L, lua_isstring(L, 1), "l_RemoveDir() argument 1: expected string, got %s", luaL_typename(L, 1));
	const char* path = lua_tostring(L, 1);
	bool recursive = false;
	if (n > 1) {
		ui_LAssert(L, lua_isboolean(L, 2), "l_RemoveDir() argument 2: expected boolean, got %s", luaL_typename(L, 2));
		recursive = lua_toboolean(L, 2);
	}
	struct stat st;
	int err = 0;
	if (stat(path, &st) != 0) {
		err = errno;
	}
	else if (!S_ISDIR(st.st_mode)) {
		err = ENOTDIR;
	}
	else if ((recursive ? removeAll(path) : rmdir(path)) != 0) {
		err = errno;
	}
	if (err) {
		lua_pushnil(L);
		lua_pushstring(L, strerror(err));
		return 2;
	}
	ui_SetFsDirty();
	lua_pushboolean(L, 1);
	return 1;
}

static int l_SetWorkDir(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: SetWorkDir(path)");
	ui_LAssert(L, lua_isstring(L, 1), "SetWorkDir() argument 1: expected string, got %s", luaL_typename(L, 1));
	const char* path = lua_tostring(L, 1);
	if (chdir(path) == 0) {
		free(ui.scriptWorkDir);
		char cwd[4096];
		ui.scriptWorkDir = sg_strdup(getcwd(cwd, sizeof(cwd)) ? cwd : path);
	}
	return 0;
}

static int l_GetWorkDir(lua_State* L)
{
	lua_pushstring(L, ui.scriptWorkDir);
	return 1;
}

static int l_LaunchSubScript(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 3, "Usage: LaunchSubScript(scriptText, funcList, subList[, ...])");
	for (int i = 1; i <= 3; i++) {
		ui_LAssert(L, lua_isstring(L, i), "LaunchSubScript() argument %d: expected string, got %s", i, luaL_typename(L, i));
	}
	for (int i = 4; i <= n; i++) {
		ui_LAssert(L, lua_isnil(L, i) || lua_isboolean(L, i) || lua_isnumber(L, i) || lua_isstring(L, i),
			"LaunchSubScript() argument %d: only nil, boolean, number and string types can be passed to sub script", i);
	}
	unsigned slot = (unsigned)-1;
	for (unsigned i = 0; i < ui.subScriptSize; i++) {
		if (!ui.subScriptList[i]) {
			slot = i;
			break;
		}
	}
	if (slot == (unsigned)-1) {
		slot = ui.subScriptSize;
		ui.subScriptSize <<= 1;
		ui.subScriptList = realloc(ui.subScriptList, sizeof(sg_subscript_t*) * ui.subScriptSize);
		for (unsigned i = slot; i < ui.subScriptSize; i++) {
			ui.subScriptList[i] = NULL;
		}
	}
	int err = 0;
	sg_subscript_t* ss = ss_Start(L, slot, &err);
	if (err) {
		/* The load error message is on top of the stack */
		return lua_error(L);
	}
	ui.subScriptList[slot] = ss;
	if (ss) {
		lua_pushlightuserdata(L, (void*)(uintptr_t)slot);
	}
	else {
		lua_pushnil(L);
	}
	return 1;
}

static int l_AbortSubScript(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: AbortSubScript(ssID)");
	ui_LAssert(L, lua_islightuserdata(L, 1), "AbortSubScript() argument 1: expected subscript ID, got %s", luaL_typename(L, 1));
	unsigned slot = (unsigned)(uintptr_t)lua_touserdata(L, 1);
	ui_LAssert(L, slot < ui.subScriptSize && ui.subScriptList[slot], "AbortSubScript() argument 1: invalid subscript ID");
	ui_LAssert(L, ss_IsRunning(ui.subScriptList[slot]), "AbortSubScript(): subscript isn't running");
	ss_Free(ui.subScriptList[slot]);
	ui.subScriptList[slot] = NULL;
	return 0;
}

static int l_IsSubScriptRunning(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: IsSubScriptRunning(ssID)");
	ui_LAssert(L, lua_islightuserdata(L, 1), "IsSubScriptRunning() argument 1: expected subscript ID, got %s", luaL_typename(L, 1));
	unsigned slot = (unsigned)(uintptr_t)lua_touserdata(L, 1);
	ui_LAssert(L, slot < ui.subScriptSize && ui.subScriptList[slot], "IsSubScriptRunning() argument 1: invalid subscript ID");
	lua_pushboolean(L, ss_IsRunning(ui.subScriptList[slot]));
	return 1;
}

/* std::filesystem::path::has_extension */
static bool hasExtension(const char* name)
{
	const char* base = strrchr(name, '/');
	const char* bs = strrchr(name, '\\');
	if (bs && (!base || bs > base)) base = bs;
	base = base ? base + 1 : name;
	if (!strcmp(base, ".") || !strcmp(base, "..")) return false;
	const char* dot = strrchr(base, '.');
	return dot && dot != base;
}

static char* moduleFileName(const char* modName)
{
	size_t len = strlen(modName);
	char* fileName = malloc(len + 5);
	memcpy(fileName, modName, len + 1);
	if (!hasExtension(modName)) {
		memcpy(fileName + len, ".lua", 5);
	}
	for (char* c = fileName; *c; c++) {
		if (*c == '\\') *c = '/';
	}
	return fileName;
}

static int l_LoadModule(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: LoadModule(name[, ...])");
	ui_LAssert(L, lua_isstring(L, 1), "LoadModule() argument 1: expected string, got %s", luaL_typename(L, 1));
	char* fileName = moduleFileName(lua_tostring(L, 1));
	sys_SetWorkDir(ui.scriptPath);
	int err = luaL_loadfile(L, fileName);
	sys_SetWorkDir(ui.scriptWorkDir);
	if (err) {
		lua_pushfstring(L, "LoadModule() error loading '%s' (%d):\n%s", fileName, err, lua_tostring(L, -1));
		free(fileName);
		return lua_error(L);
	}
	free(fileName);
	lua_replace(L, 1);
	lua_call(L, n - 1, LUA_MULTRET);
	luaL_pobnative(L);  /* native code for helpers the module defined */
	return lua_gettop(L);
}

static int l_PLoadModule(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: PLoadModule(name[, ...])");
	ui_LAssert(L, lua_isstring(L, 1), "PLoadModule() argument 1: expected string, got %s", luaL_typename(L, 1));
	char* fileName = moduleFileName(lua_tostring(L, 1));
	sys_SetWorkDir(ui.scriptPath);
	int err = luaL_loadfile(L, fileName);
	sys_SetWorkDir(ui.scriptWorkDir);
	free(fileName);
	if (err) {
		return 1;
	}
	lua_replace(L, 1);
	lua_getfield(L, LUA_REGISTRYINDEX, "traceback");
	lua_insert(L, 1);
	err = lua_pcall(L, n - 1, LUA_MULTRET, 1);
	if (err) {
		return 1;
	}
	luaL_pobnative(L);  /* native code for helpers the module defined */
	lua_pushnil(L);
	lua_replace(L, 1);
	return lua_gettop(L);
}

static int l_PCall(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: PCall(func[, ...])");
	ui_LAssert(L, lua_isfunction(L, 1), "PCall() argument 1: expected function, got %s", luaL_typename(L, 1));
	lua_getfield(L, LUA_REGISTRYINDEX, "traceback");
	lua_insert(L, 1);
	int err = lua_pcall(L, n - 1, LUA_MULTRET, 1);
	if (err) {
		return 1;
	}
	lua_pushnil(L);
	lua_replace(L, 1);
	return lua_gettop(L);
}

static int l_ConPrintf(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: ConPrintf(fmt[, ...])");
	ui_LAssert(L, lua_isstring(L, 1), "ConPrintf() argument 1: expected string, got %s", luaL_typename(L, 1));
	lua_pushvalue(L, lua_upvalueindex(1));
	lua_insert(L, 1);
	lua_call(L, n, 1);
	ui_LAssert(L, lua_isstring(L, 1), "ConPrintf() error: string.format returned non-string");
	con_Printf("%s\n", lua_tostring(L, 1));
	return 0;
}

static void printTableItter(lua_State* L, int index, int level, bool recurse)
{
	lua_checkstack(L, 5);
	lua_pushnil(L);
	while (lua_next(L, index)) {
		for (int t = 0; t < level; t++) con_Print("  ");
		if (lua_type(L, -2) == LUA_TSTRING) {
			con_Printf("[\"%s^7\"] = ", lua_tostring(L, -2));
		}
		else {
			lua_pushvalue(L, 2);
			lua_pushvalue(L, -3);
			lua_call(L, 1, 1);
			con_Printf("%s = ", lua_tostring(L, -1));
			lua_pop(L, 1);
		}
		if (lua_type(L, -1) == LUA_TTABLE) {
			bool expand = recurse;
			if (expand) {
				lua_pushvalue(L, -1);
				lua_gettable(L, 3);
				expand = lua_toboolean(L, -1) == 0;
				lua_pop(L, 1);
			}
			if (expand) {
				lua_pushvalue(L, -1);
				lua_pushboolean(L, 1);
				lua_settable(L, 3);
				con_Printf("table: %08x {\n", (unsigned)(uintptr_t)lua_topointer(L, -1));
				printTableItter(L, lua_gettop(L), level + 1, true);
				for (int t = 0; t < level; t++) con_Print("  ");
				con_Print("}\n");
			}
			else {
				con_Printf("table: %08x { ... }\n", (unsigned)(uintptr_t)lua_topointer(L, -1));
			}
		}
		else if (lua_type(L, -1) == LUA_TSTRING) {
			con_Printf("\"%s\"\n", lua_tostring(L, -1));
		}
		else {
			lua_pushvalue(L, 2);
			lua_pushvalue(L, -2);
			lua_call(L, 1, 1);
			con_Printf("%s\n", lua_tostring(L, -1));
			lua_pop(L, 1);
		}
		lua_pop(L, 1);
	}
}

static int l_ConPrintTable(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: ConPrintTable(tbl[, noRecurse])");
	ui_LAssert(L, lua_istable(L, 1), "ConPrintTable() argument 1: expected table, got %s", luaL_typename(L, 1));
	bool recurse = lua_toboolean(L, 2) == 0;
	lua_settop(L, 1);
	lua_getglobal(L, "tostring");
	lua_newtable(L);
	lua_pushvalue(L, 1);
	lua_pushboolean(L, 1);
	lua_settable(L, 3);
	printTableItter(L, 1, 0, recurse);
	return 0;
}

static int l_ConExecute(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: ConExecute(cmd)");
	ui_LAssert(L, lua_isstring(L, 1), "ConExecute() argument 1: expected string, got %s", luaL_typename(L, 1));
	con_Execute(lua_tostring(L, 1));
	return 0;
}

static int l_ConClear(lua_State* L)
{
	(void)L;
	con_Clear();
	return 0;
}

static int l_print(lua_State* L)
{
	int n = lua_gettop(L);
	lua_getglobal(L, "tostring");
	for (int i = 1; i <= n; i++) {
		lua_pushvalue(L, -1);
		lua_pushvalue(L, i);
		lua_call(L, 1, 1);
		const char* s = lua_tostring(L, -1);
		ui_LAssert(L, s != NULL, "print() error: tostring returned non-string");
		if (i > 1) con_Print(" ");
		con_Print(s);
		lua_pop(L, 1);
	}
	con_Print("\n");
	return 0;
}

static int l_SpawnProcess(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: SpawnProcess(cmdName[, args])");
	ui_LAssert(L, lua_isstring(L, 1), "SpawnProcess() argument 1: expected string, got %s", luaL_typename(L, 1));
	con_Warning("SpawnProcess('%s') is not available in the browser", lua_tostring(L, 1));
	return 0;
}

static int l_OpenURL(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: OpenURL(url)");
	ui_LAssert(L, lua_isstring(L, 1), "OpenURL() argument 1: expected string, got %s", luaL_typename(L, 1));
	js_open_url(lua_tostring(L, 1));
	return 0;
}

static int l_SetProfiling(lua_State* L)
{
	int n = lua_gettop(L);
	ui_LAssert(L, n >= 1, "Usage: SetProfiling(isEnabled)");
	return 0;
}

static int l_Restart(lua_State* L)
{
	(void)L;
	ui.restartFlag = true;
	return 0;
}

static int l_Exit(lua_State* L)
{
	int n = lua_gettop(L);
	const char* msg = NULL;
	if (n >= 1 && !lua_isnil(L, 1)) {
		ui_LAssert(L, lua_isstring(L, 1), "Exit() argument 1: expected string or nil, got %s", luaL_typename(L, 1));
		msg = lua_tostring(L, 1);
	}
	js_exit(msg);
	ui.didExit = true;
	return 0;
}

static int l_TakeScreenshot(lua_State* L)
{
	(void)L;
	con_Execute("screenshot");
	return 0;
}

static int l_SetForeground(lua_State* L)
{
	(void)L;
	return 0;
}

/* ==================== Registration ==================== */

#define ADDFUNC(n) lua_pushcclosure(L, l_##n, 0); lua_setglobal(L, #n);
#define ADDFUNCCL(n, u) lua_pushcclosure(L, l_##n, u); lua_setglobal(L, #n);
#define ADDMETHOD(name, fn) lua_pushcfunction(L, fn); lua_setfield(L, -2, name);

int ui_InitAPI(lua_State* L)
{
	/* Callbacks */
	lua_newtable(L);
	lua_pushvalue(L, -1);
	ADDFUNCCL(SetCallback, 1);
	lua_pushvalue(L, -1);
	ADDFUNCCL(GetCallback, 1);
	lua_pushvalue(L, -1);
	ADDFUNCCL(SetMainObject, 1);
	lua_setfield(L, LUA_REGISTRYINDEX, "uicallbacks");

	/* Image handles */
	lua_newtable(L);
	lua_pushvalue(L, -1);
	ADDFUNCCL(NewImageHandle, 1);
	lua_pushvalue(L, -1);
	lua_setfield(L, -2, "__index");
	ADDMETHOD("__gc", l_imgHandleGC);
	ADDMETHOD("Load", l_imgHandleLoad);
	ADDMETHOD("Unload", l_imgHandleUnload);
	ADDMETHOD("IsValid", l_imgHandleIsValid);
	ADDMETHOD("IsLoading", l_imgHandleIsLoading);
	ADDMETHOD("SetLoadingPriority", l_imgHandleSetLoadingPriority);
	ADDMETHOD("ImageSize", l_imgHandleImageSize);
	ADDMETHOD("LoadArtRectangle", l_imgHandleLoadArtRectangle);
	ADDMETHOD("LoadArtArcBand", l_imgHandleLoadArtArcBand);
	lua_setfield(L, LUA_REGISTRYINDEX, "uiimghandlemeta");

	/* Art handles */
	lua_newtable(L);
	lua_pushvalue(L, -1);
	ADDFUNCCL(NewArtHandle, 1);
	lua_pushvalue(L, -1);
	lua_setfield(L, -2, "__index");
	ADDMETHOD("__gc", l_artHandleGC);
	ADDMETHOD("Size", l_artHandleSize);
	lua_setfield(L, LUA_REGISTRYINDEX, "uiarthandlemeta");

	/* Rendering */
	ADDFUNC(RenderInit);
	ADDFUNC(GetScreenSize);
	ADDFUNC(GetScreenScale);
	ADDFUNC(SetClearColor);
	ADDFUNC(SetDrawLayer);
	ADDFUNC(GetDrawLayer);
	ADDFUNC(SetViewport);
	ADDFUNC(SetDrawColor);
	ADDFUNC(GetDrawColor);
	ADDFUNC(SetDPIScaleOverridePercent);
	ADDFUNC(GetDPIScaleOverridePercent);
	ADDFUNC(DrawImage);
	ADDFUNC(DrawImageQuad);
	ADDFUNC(DrawString);
	ADDFUNC(DrawStringWidth);
	ADDFUNC(DrawStringCursorIndex);
	ADDFUNC(StripEscapes);
	ADDFUNC(GetAsyncCount);

	/* Search handles */
	lua_newtable(L);
	lua_pushvalue(L, -1);
	ADDFUNCCL(NewFileSearch, 1);
	lua_pushvalue(L, -1);
	lua_setfield(L, -2, "__index");
	ADDMETHOD("__gc", l_searchHandleGC);
	ADDMETHOD("NextFile", l_searchHandleNextFile);
	ADDMETHOD("GetFileName", l_searchHandleGetFileName);
	ADDMETHOD("GetFileSize", l_searchHandleGetFileSize);
	ADDMETHOD("GetFileModifiedTime", l_searchHandleGetFileModifiedTime);
	lua_setfield(L, LUA_REGISTRYINDEX, "uisearchhandlemeta");

	/* General functions */
	ADDFUNC(GetCloudProvider);
	ADDFUNC(SetWindowTitle);
	ADDFUNC(GetCursorPos);
	ADDFUNC(SetCursorPos);
	ADDFUNC(ShowCursor);
	ADDFUNC(IsKeyDown);
	ADDFUNC(Copy);
	ADDFUNC(Paste);
	ADDFUNC(Deflate);
	ADDFUNC(Inflate);
	ADDFUNC(GetTime);
	ADDFUNC(GetScriptPath);
	ADDFUNC(GetRuntimePath);
	ADDFUNC(GetUserPath);
	ADDFUNC(MakeDir);
	ADDFUNC(RemoveDir);
	ADDFUNC(SetWorkDir);
	ADDFUNC(GetWorkDir);
	ADDFUNC(LaunchSubScript);
	ADDFUNC(AbortSubScript);
	ADDFUNC(IsSubScriptRunning);
	ADDFUNC(LoadModule);
	ADDFUNC(PLoadModule);
	ADDFUNC(PCall);
	lua_getglobal(L, "string");
	lua_getfield(L, -1, "format");
	ADDFUNCCL(ConPrintf, 1);
	lua_pop(L, 1);
	ADDFUNC(ConPrintTable);
	ADDFUNC(ConExecute);
	ADDFUNC(ConClear);
	ADDFUNC(print);
	ADDFUNC(SpawnProcess);
	ADDFUNC(OpenURL);
	ADDFUNC(SetProfiling);
	ADDFUNC(TakeScreenshot);
	ADDFUNC(Restart);
	ADDFUNC(Exit);
	ADDFUNC(SetForeground);
	lua_getglobal(L, "os");
	lua_pushcfunction(L, l_Exit);
	lua_setfield(L, -2, "exit");
	lua_pop(L, 1);
	return 0;
}
