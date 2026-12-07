/*
** SimpleGraphic for the browser: shared declarations of the host.
**
** The host reimplements the SimpleGraphic runtime (github.com/
** PathOfBuildingCommunity/PathOfBuilding-SimpleGraphic) that Path of
** Building's Lua code is written against. File and function names follow
** SimpleGraphic's so that changes there can be mirrored here:
**
**   sg_main.c      ui_main.cpp      (script lifecycle, frame, input)
**   sg_api.c       ui_api.cpp       (the Lua API)
**   sg_render.c    r_main.cpp       (layers, batching, frame elision)
**   sg_font.c      r_font.cpp       (bitmap fonts)
**   sg_texture.c   r_texture.cpp    (texture loading)
**   sg_subscript.c ui_subscript.cpp (sub scripts)
**   sg_console.c   ui_console.cpp, common/console.cpp
**   sg_curl.c      lcurl (the subset Path of Building uses)
**
** Everything platform-specific (WebGL, input, clipboard, network, storage) is
** done by the JavaScript runtime in web/shell through the js_* functions
** declared at the end of this file.
*/
#ifndef POBWEB_SG_H
#define POBWEB_SG_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "lua.h"
#include "lauxlib.h"
#include "codec.h"

/* ==================== Keys (common/keylist.h) ==================== */

enum {
	KEY_LMOUSE = 128,
	KEY_MMOUSE,
	KEY_RMOUSE,
	KEY_MOUSE4,
	KEY_MOUSE5,
	KEY_MWHEELUP,
	KEY_MWHEELDOWN,
	KEY_BACK,
	KEY_TAB,
	KEY_RETURN,
	KEY_ESCAPE,
	KEY_SHIFT,
	KEY_CTRL,
	KEY_ALT,
	KEY_PAUSE,
	KEY_PGUP,
	KEY_PGDN,
	KEY_END,
	KEY_HOME,
	KEY_PRINTSCRN,
	KEY_INSERT,
	KEY_DELETE,
	KEY_UP,
	KEY_DOWN,
	KEY_LEFT,
	KEY_RIGHT,
	KEY_F1,
	KEY_F2,
	KEY_F3,
	KEY_F4,
	KEY_F5,
	KEY_F6,
	KEY_F7,
	KEY_F8,
	KEY_F9,
	KEY_F10,
	KEY_F11,
	KEY_F12,
	KEY_F13,
	KEY_F14,
	KEY_F15,
	KEY_NUMLOCK,
	KEY_SCROLL,
};

enum {
	KE_KEYDOWN,
	KE_KEYUP,
	KE_CHAR,
	KE_DBLCLK,
};

/* ==================== Colours ==================== */

typedef float col4_t[4];

extern const float sg_colorEscape[10][4];
int sg_IsColorEscape(const char* str);
/* Escape length at str[0] of a codepoint string (0 if none) */
int sg_IsColorEscapeU32(const uint32_t* str, size_t len);
void sg_ReadColorEscape(const char* str, int len, float* out);
/* Decodes UTF-8 as SimpleGraphic's IndexUTF8ToUTF32. Returns the number of
** codepoints; offsets (optional) receives the byte offset of each. */
size_t sg_DecodeUTF8(const char* str, size_t len, uint32_t* out, uint32_t* offsets);

/* ==================== Console (common/console.cpp) ==================== */

void con_Init(void);
void con_Print(const char* text);
void con_Printf(const char* fmt, ...);
void con_Warning(const char* fmt, ...);
void con_Clear(void);
void con_Scroll(int mode);      /* 0 = up, 1 = down, 2 = bottom */
const char* con_EnumLines(int* index);
void con_Execute(const char* cmd);
void con_ExecCommands(bool deferUnknown);
int con_CvarInt(const char* name);
void con_InputKeyEvent(int key, int type);
const char* con_Input(int* caret);
void con_ClearInput(void);

/* The UI console (ui_console.cpp) */
bool conui_KeyEvent(int key, int type);
void conui_Render(void);

/* ==================== Textures (r_texture.cpp) ==================== */

enum {
	TEX_INIT,
	TEX_IN_QUEUE,
	TEX_PROCESSING,
	TEX_SIZE_KNOWN,
	TEX_PENDING_UPLOAD,
	TEX_DONE,
};

typedef struct sg_tex_s {
	int id;             /* JavaScript-side texture id */
	int status;
	int flags;
	int error;
	int fileWidth, fileHeight;
	int stackLayers;
	int loadPri;
	char* fileName;
	struct sg_tex_s* nextLoad;
} sg_tex_t;

sg_tex_t* tex_Create(const char* fileName, int flags);
sg_tex_t* tex_CreateFromImage(codec_image_t* img, int flags);
void tex_Free(sg_tex_t* tex);
void tex_ForceLoad(sg_tex_t* tex);
void tex_AbortLoad(sg_tex_t* tex);
int tex_AsyncCount(void);
void tex_Init(void);
sg_tex_t* tex_ById(int id);

/* ==================== Renderer (r_main.cpp) ==================== */

typedef struct {
	int x, y, w, h;
} sg_viewport_t;

typedef struct sg_shader_s {
	char* name;
	uint32_t nameHash;
	int refCount;
	int flags;
	sg_tex_t* tex;
} sg_shader_t;

typedef struct {
	sg_shader_t* sh;
} sg_shaderHnd_t;

enum { F_LEFT, F_CENTRE, F_RIGHT, F_CENTRE_X, F_RIGHT_X };
enum { F_FIXED, F_VAR, F_VAR_BOLD, F_FONTIN_SC, F_FONTIN_SC_ITALIC, F_FONTIN, F_FONTIN_ITALIC, F_NUMFONTS };

typedef struct sg_layer_s sg_layer_t;

typedef struct {
	bool initialised;
	bool apiDpiAware;
	int dpiScaleOverridePercent;
	/* Window state, from the JavaScript side */
	int winW, winH;         /* window size in CSS pixels (vid.size) */
	int fbW, fbH;           /* framebuffer size (vid.fbSize) */
	float dpiScale;         /* vid.dpiScale */
	col4_t drawColor;
	col4_t clearColor;
	sg_viewport_t curViewport;
	sg_layer_t* curLayer;
	sg_shaderHnd_t* whiteImage;
	int texMaxDim;
	bool texBC7, texS3TC;
	int maxTexUnits;
} sg_renderer_t;

extern sg_renderer_t r;

void r_Init(bool dpiAware);
void r_BeginFrame(void);
void r_EndFrame(void);
void r_PurgeShaders(void);
void r_InvalidateFrame(void);
sg_shaderHnd_t* r_RegisterShader(const char* name, int flags);
sg_shaderHnd_t* r_RegisterShaderFromImage(codec_image_t* img, int flags);
void r_FreeShaderHandle(sg_shaderHnd_t* hnd);
int r_ShaderStackCount(sg_shaderHnd_t* hnd);   /* -1 if not loaded */
void r_GetShaderImageSize(sg_shaderHnd_t* hnd, int* width, int* height);
void r_SetShaderLoadingPriority(sg_shaderHnd_t* hnd, int pri);
void r_SetClearColor(const float* col);
void r_SetDrawLayer(int layer, int subLayer);
void r_SetDrawSubLayer(int subLayer);
int r_GetDrawLayer(void);
void r_SetViewport(int x, int y, int width, int height);
void r_SetViewportFull(void);
void r_DrawColor(const float* col);
void r_DrawColorDword(uint32_t col);
void r_GetDrawColor(float* col);
void r_DrawImage(sg_shaderHnd_t* hnd, float x, float y, float w, float h, float s1, float t1, float s2, float t2, int stackLayer);
void r_DrawImageQuad(sg_shaderHnd_t* hnd, const float* xy, const float* uv, int stackLayer);
void r_DrawString(float x, float y, int align, int height, const float* col, int font, const char* str);
int r_DrawStringWidth(int height, int font, const char* str);
int r_DrawStringCursorIndex(int height, int font, const char* str, int curX, int curY);
int r_VirtualScreenWidth(void);
int r_VirtualScreenHeight(void);
float r_VirtualScreenScaleFactor(void);
int r_VirtualMap(int properValue);
int r_VirtualUnmap(int mappedValue);

/* Layer command emission, used by the font renderer */
void r_LayerBind(sg_tex_t* tex);
void r_LayerColor(const float* col);
void r_LayerQuad(float s0, float t0, float x0, float y0, float s1, float t1, float x1, float y1,
	float s2, float t2, float x2, float y2, float s3, float t3, float x3, float y3, int stackLayer);

/* ==================== Fonts (r_font.cpp) ==================== */

void font_InitAll(void);
void font_Draw(int font, float x, float y, int align, int height, float* col, const uint32_t* str, size_t len);
int font_StringWidth(int font, int height, const uint32_t* str, size_t len);
size_t font_StringCursorIndex(int font, int height, const uint32_t* str, size_t len, int curX, int curY);

/* ==================== UI main (ui_main.cpp) ==================== */

typedef struct sg_subscript_s sg_subscript_t;

typedef struct {
	lua_State* L;
	char* scriptName;       /* absolute path of the script */
	char* scriptPath;       /* directory of the script */
	char* scriptWorkDir;
	char* runtimePath;
	char* userPath;
	int scriptArgc;
	char** scriptArgv;
	bool restartFlag;
	bool didExit;
	bool renderEnable;
	bool inLua;
	bool hasActiveCoroutine;
	bool rendererReady;
	int cursorX, cursorY;
	int pendingCursorX, pendingCursorY;
	unsigned frameSerial;
	float lastColor[4];
	sg_subscript_t** subScriptList;
	unsigned subScriptSize;
	int framesSinceWindowHidden;
	/* Window/input state, from the JavaScript side */
	bool winVisible, winActive, cursorOver;
	uint8_t heldKeyState[KEY_SCROLL + 1];
	double baseTime;
} sg_ui_t;

extern sg_ui_t ui;

#define UI_REGISTRY_KEY 0x5047   /* registry slot of the ui pointer (unused value) */

void ui_LAssert(lua_State* L, int cond, const char* fmt, ...);
int ui_IsUserData(lua_State* L, int index, const char* metaName);
int ui_PushCallback(const char* name);
void ui_PCall(int narg, int nret);
void ui_DoError(const char* msg, const char* error);
const char* ui_NameForKey(int key);
int ui_KeyForName(const char* keyName);
void ui_RenderInit(bool dpiAware);
int ui_InitAPI(lua_State* L);
void ui_SetFsDirty(void);
int sys_GetTime(void);
bool sys_IsKeyDown(int key);
/* The working directory used while Lua runs (SimpleGraphic changes the
** process working directory around each script call). */
void sys_SetWorkDir(const char* dir);
/* Opens the libraries of a SimpleGraphic Lua state (LuaJIT's, plus the C
** modules of the Windows runtime) */
void ui_OpenLibs(lua_State* L);

/* ==================== Sub scripts (ui_subscript.cpp) ==================== */

sg_subscript_t* ss_Start(lua_State* mainL, unsigned id, int* err);
void ss_SetSlice(double ms);
void ss_Frame(sg_subscript_t* ss);
bool ss_IsRunning(sg_subscript_t* ss);
size_t ss_GetScriptMemory(sg_subscript_t* ss);
void ss_Free(sg_subscript_t* ss);
/* True while a sub script has work to do (runs frames like SimpleGraphic's
** threads would). */
bool ss_AnyBusy(void);
/* Whether L is a sub script that can wait for I/O by yielding, and the yield
** itself (resumed at k once the frame loop resumes the script again) */
bool ss_CanYield(lua_State* L);
int ss_YieldIO(lua_State* L, lua_KContext ctx, lua_KFunction k);

/* ==================== lcurl (sg_curl.c) ==================== */

int luaopen_lcurl_safe(lua_State* L);
int luaopen_lzip(lua_State* L);
int luaopen_sha1(lua_State* L);
int luaopen_socket_core(lua_State* L);
int luaopen_lcurl(lua_State* L);

/* ==================== Utilities ==================== */

char* sg_strdup(const char* s);
uint32_t sg_StringHash(const char* str, uint32_t mask);
/* Joins a relative path onto a directory (result is malloc'd) */
char* sg_PathJoin(const char* dir, const char* path);
char* sg_PathNormalize(const char* path);

/* ==================== JavaScript runtime (web/shell/lib.js) ==================== */

/* Textures. Formats are codec PIXFMT_* values. */
void js_tex_upload(int id, int flags, int format, int srgb, int width, int height, int layers, int levels, const uint8_t* data, const size_t* levelSizes);
void js_tex_load(int id, const char* path, int flags, int pri);
void js_tex_priority(int id, int pri);
void js_tex_free(int id);
/* Returns 1 if path is a program asset fetched from the server, filling
** info with its width, height and layers (0 when not an image) */
int js_asset_info(const char* path, int* info);
/* Draws a frame: see r_EndFrame for the layout of the buffers. */
void js_render(const int32_t* batches, int numBatches, const void* vertices, int numQuads, const float* clearColor);
void js_present_elided(void);

void js_clipboard_copy(const char* text);
char* js_clipboard_paste(void);   /* malloc'd, or NULL */
void js_open_url(const char* url);
void js_set_title(const char* title);
void js_con_print(const char* text);
void js_exit(const char* msg);
void js_fs_dirty(void);
double js_now(void);

/* Network requests for lcurl: returns a request id */
int js_fetch(const char* url, const char* method, const char* headers, const uint8_t* body, size_t bodyLen, int followRedirects, const char* userAgent);
/* Polls a request: 0 = running, 1 = done, -1 = failed */
int js_fetch_poll(int reqId);
/* Results; strings and bodies are malloc'd */
int js_fetch_status(int reqId);
char* js_fetch_headers(int reqId);
uint8_t* js_fetch_body(int reqId, size_t* len);
char* js_fetch_error(int reqId);
char* js_fetch_url(int reqId);
void js_fetch_free(int reqId);
/* Synchronous request, for callers that cannot yield */
void js_fetch_sync(int reqId);

/* Local servers (sg_socket.c): on = 1 when a server waits for a
** connection on 'port', 0 when it stops waiting; poll returns the address
** the user gave for it (malloc'd) or NULL, with *state -1 if the user
** cancelled */
void js_socket_listen(int port, int on);
char* js_socket_poll(int port, int* state);

#endif
