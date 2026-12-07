/*
** Script lifecycle, frame and input (ui_main.cpp, core_main.cpp and the
** parts of sys_main.cpp/sys_video.cpp that the UI relies on).
**
** The JavaScript runtime drives the host through the pobweb_* exports at the
** end of this file: it calls pobweb_init once, pobweb_frame once per
** animation frame, and forwards input and window state as it arrives.
*/
#include "sg.h"
#include "lualib.h"
#include "lpobcompat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <ctype.h>
#include <unistd.h>
#include <emscripten.h>

sg_ui_t ui;

/* ==================== Key names ==================== */

static const struct {
	int key;
	const char* str;
} ui_keyNameMap[] = {
	{ KEY_LMOUSE, "LEFTBUTTON" },
	{ KEY_MMOUSE, "MIDDLEBUTTON" },
	{ KEY_RMOUSE, "RIGHTBUTTON" },
	{ KEY_MOUSE4, "MOUSE4" },
	{ KEY_MOUSE5, "MOUSE5" },
	{ KEY_MWHEELUP, "WHEELUP" },
	{ KEY_MWHEELDOWN, "WHEELDOWN" },
	{ KEY_BACK, "BACK" },
	{ KEY_TAB, "TAB" },
	{ KEY_RETURN, "RETURN" },
	{ KEY_ESCAPE, "ESCAPE" },
	{ KEY_SHIFT, "SHIFT" },
	{ KEY_CTRL, "CTRL" },
	{ KEY_ALT, "ALT" },
	{ KEY_PAUSE, "PAUSE" },
	{ KEY_PGUP, "PAGEUP" },
	{ KEY_PGDN, "PAGEDOWN" },
	{ KEY_END, "END" },
	{ KEY_HOME, "HOME" },
	{ KEY_PRINTSCRN, "PRINTSCREEN" },
	{ KEY_INSERT, "INSERT" },
	{ KEY_DELETE, "DELETE" },
	{ KEY_UP, "UP" },
	{ KEY_DOWN, "DOWN" },
	{ KEY_LEFT, "LEFT" },
	{ KEY_RIGHT, "RIGHT" },
	{ KEY_F1, "F1" },
	{ KEY_F2, "F2" },
	{ KEY_F3, "F3" },
	{ KEY_F4, "F4" },
	{ KEY_F5, "F5" },
	{ KEY_F6, "F6" },
	{ KEY_F7, "F7" },
	{ KEY_F8, "F8" },
	{ KEY_F9, "F9" },
	{ KEY_F10, "F10" },
	{ KEY_F11, "F11" },
	{ KEY_F12, "F12" },
	{ KEY_F13, "F13" },
	{ KEY_F14, "F14" },
	{ KEY_F15, "F15" },
	{ KEY_NUMLOCK, "NUMLOCK" },
	{ KEY_SCROLL, "SCROLLLOCK" },
	{ 0, NULL },
};

const char* ui_NameForKey(int key)
{
	for (int i = 0; ui_keyNameMap[i].key; i++) {
		if (ui_keyNameMap[i].key == key) {
			return ui_keyNameMap[i].str;
		}
	}
	return "?";
}

int ui_KeyForName(const char* keyName)
{
	if (keyName[1]) {
		for (int i = 0; ui_keyNameMap[i].key; i++) {
			if (!strcasecmp(keyName, ui_keyNameMap[i].str)) {
				return ui_keyNameMap[i].key;
			}
		}
	}
	else {
		unsigned char c = (unsigned char)*keyName;
		if (isalpha(c)) {
			return tolower(c);
		}
		else if (c == ' ' || isdigit(c)) {
			return c;
		}
	}
	return 0;
}

/* ==================== System ==================== */

int sys_GetTime(void)
{
	return (int)(js_now() - ui.baseTime);
}

bool sys_IsKeyDown(int key)
{
	if (key >= 0 && key < (int)sizeof(ui.heldKeyState)) {
		return ui.heldKeyState[key] != 0;
	}
	return false;
}

void sys_SetWorkDir(const char* dir)
{
	if (chdir(dir ? dir : ui.runtimePath) != 0) {
		con_Warning("cannot change working directory to '%s'", dir ? dir : ui.runtimePath);
	}
}

void ui_SetFsDirty(void)
{
	js_fs_dirty();
}

/* ==================== Lua interface utilities ==================== */

void ui_LAssert(lua_State* L, int cond, const char* fmt, ...)
{
	if (!cond) {
		va_list va;
		va_start(va, fmt);
		lua_pushvfstring(L, fmt, va);
		va_end(va);
		lua_error(L);
	}
}

int ui_IsUserData(lua_State* L, int index, const char* metaName)
{
	if (lua_type(L, index) != LUA_TUSERDATA || lua_getmetatable(L, index) == 0) {
		return 0;
	}
	lua_getfield(L, LUA_REGISTRYINDEX, metaName);
	int ret = lua_rawequal(L, -2, -1);
	lua_pop(L, 2);
	return ret;
}

int ui_PushCallback(const char* name)
{
	lua_State* L = ui.L;
	lua_getfield(L, LUA_REGISTRYINDEX, "uicallbacks");
	lua_getfield(L, -1, name);
	if (lua_isfunction(L, -1)) {
		lua_remove(L, -2);
		return 0;
	}
	lua_pop(L, 1);
	lua_getfield(L, -1, "MainObject");
	lua_remove(L, -2);
	if (lua_istable(L, -1)) {
		lua_getfield(L, -1, name);
		if (lua_isfunction(L, -1)) {
			lua_insert(L, -2);
			return 1;
		}
		lua_pop(L, 2);
	}
	else {
		lua_pop(L, 1);
	}
	return -1;
}

void ui_DoError(const char* msg, const char* error)
{
	size_t len = strlen(msg) + strlen(ui.scriptName) + strlen(error ? error : "") + 30;
	char* errText = malloc(len);
	snprintf(errText, len, "--- SCRIPT ERROR ---\n%s '%s':\n%s\n", msg, ui.scriptName, error ? error : "");
	con_Print(errText);
	js_exit(errText);
	free(errText);
	ui.didExit = true;
}

void ui_PCall(int narg, int nret)
{
	lua_State* L = ui.L;
	sys_SetWorkDir(ui.scriptWorkDir);
	ui.inLua = true;
	ui.hasActiveCoroutine = false;
	int err = lua_pcall(L, narg, nret, 1);
	lua_getglobal(L, "coroutine");
	lua_getfield(L, -1, "_list");
	lua_pcall(L, 0, 1, 0);
	if (lua_istable(L, -1)) {
		lua_pushnil(L);
		while (lua_next(L, -2)) {
			lua_State* co = lua_tothread(L, -2);
			if (co && lua_status(co) == LUA_YIELD) {
				ui.hasActiveCoroutine = true;
			}
			lua_pop(L, 1);
		}
	}
	lua_pop(L, 2);
	ui.inLua = false;
	sys_SetWorkDir(NULL);
	if (err && !ui.didExit) {
		ui_DoError("Runtime error in", lua_tostring(L, -1));
	}
}

/* From lua.c */
static int traceback(lua_State* L)
{
	if (!lua_isstring(L, 1)) {
		return 1;
	}
	lua_getglobal(L, "debug");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		return 1;
	}
	lua_getfield(L, -1, "traceback");
	if (!lua_isfunction(L, -1)) {
		lua_pop(L, 2);
		return 1;
	}
	lua_pushvalue(L, 1);
	lua_pushinteger(L, 2);
	lua_call(L, 2, 1);
	return 1;
}

static int l_panicFunc(lua_State* L)
{
	char buf[4096];
	snprintf(buf, sizeof(buf), "Unprotected Lua error:\n%s", lua_tostring(L, -1));
	js_exit(buf);
	abort();
	return 0;
}

/* ==================== Modules provided by the host ==================== */

static int l_unavailableModule(lua_State* L)
{
	return luaL_error(L, "module '%s' is not available in the browser", lua_tostring(L, 1));
}

static void preload(lua_State* L, const char* name, lua_CFunction f)
{
	luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_PRELOAD_TABLE);
	lua_pushcfunction(L, f);
	lua_setfield(L, -2, name);
	lua_pop(L, 1);
}

/* File changes are persisted by the JavaScript runtime (to IndexedDB) after
** the frame in which they happen: these wrappers of io.open, os.remove and
** os.rename tell it that something may have changed. */
static int l_wrapIoOpen(lua_State* L)
{
	const char* mode = luaL_optstring(L, 2, "r");
	int n = lua_gettop(L);
	lua_pushvalue(L, lua_upvalueindex(1));
	lua_insert(L, 1);
	lua_call(L, n, LUA_MULTRET);
	if (strpbrk(mode, "wa+")) {
		js_fs_dirty();
	}
	return lua_gettop(L);
}

static int l_wrapFsChange(lua_State* L)
{
	int n = lua_gettop(L);
	lua_pushvalue(L, lua_upvalueindex(1));
	lua_insert(L, 1);
	lua_call(L, n, LUA_MULTRET);
	js_fs_dirty();
	return lua_gettop(L);
}

static void wrapFunction(lua_State* L, const char* lib, const char* name, lua_CFunction wrapper)
{
	lua_getglobal(L, lib);
	lua_getfield(L, -1, name);
	lua_pushcclosure(L, wrapper, 1);
	lua_setfield(L, -2, name);
	lua_pop(L, 1);
}

/* The libraries a SimpleGraphic Lua state starts with: LuaJIT's, the C
** modules shipped with the Windows runtime, and package.path as LuaJIT sets
** it on Windows plus SimpleGraphic's "lua/" entry. */
void ui_OpenLibs(lua_State* L)
{
	luaL_openpoblibs(L);
	preload(L, "lcurl.safe", luaopen_lcurl_safe);
	preload(L, "lcurl", luaopen_lcurl);
	preload(L, "socket.core", l_unavailableModule);
	preload(L, "lzip", luaopen_lzip);
	preload(L, "sha1", luaopen_sha1);
	lua_getglobal(L, "package");
	lua_pushfstring(L, "./?.lua;%s/lua/?.lua;%s/lua/?/init.lua", ui.runtimePath, ui.runtimePath);
	lua_setfield(L, -2, "path");
	lua_pushliteral(L, "");
	lua_setfield(L, -2, "cpath");
	lua_pop(L, 1);
	wrapFunction(L, "io", "open", l_wrapIoOpen);
	wrapFunction(L, "os", "remove", l_wrapFsChange);
	wrapFunction(L, "os", "rename", l_wrapFsChange);
}

static int l_InitAPI(lua_State* L)
{
	ui_OpenLibs(L);
	lua_getglobal(L, "package");
	lua_getfield(L, -1, "path");
	lua_pushliteral(L, ";lua/?.lua");
	lua_concat(L, 2);
	lua_setfield(L, -2, "path");
	lua_pop(L, 1);
	return ui_InitAPI(L);
}

/* ==================== Init / frame / shutdown ==================== */

void ui_RenderInit(bool dpiAware)
{
	if (ui.rendererReady) {
		return;
	}
	sys_SetWorkDir(NULL);
	con_ExecCommands(true);
	r_Init(dpiAware);
	ui.rendererReady = true;
	con_Printf("\n");
	sys_SetWorkDir(ui.scriptWorkDir);
}

static void scriptInit(void)
{
	con_Printf("UI Init\n");
	con_Printf("Script: %s\n", ui.scriptName);
	con_Printf("Script working directory: %s\n", ui.scriptWorkDir);
	js_set_title(ui.scriptName);

	ui.restartFlag = false;
	ui.didExit = false;
	ui.renderEnable = false;
	ui.inLua = false;

	con_Printf("Initialising Lua...\n");
	lua_State* L = luaL_newstate();
	ui.L = L;
	if (!L) {
		js_exit("Error: unable to create Lua state.");
		ui.didExit = true;
		return;
	}
	lua_atpanic(L, l_panicFunc);
	lua_pushlightuserdata(L, &ui);
	lua_rawseti(L, LUA_REGISTRYINDEX, UI_REGISTRY_KEY);
	lua_pushcfunction(L, traceback);
	lua_pushvalue(L, -1);
	lua_setfield(L, LUA_REGISTRYINDEX, "traceback");

	lua_gc(L, LUA_GCSTOP, 0);
	lua_pushcfunction(L, l_InitAPI);
	int err = lua_pcall(L, 0, 0, 0);
	if (err) {
		char buf[4096];
		snprintf(buf, sizeof(buf), "Error initialising Lua environment: \n%s\n", lua_tostring(L, -1));
		js_exit(buf);
		ui.didExit = true;
		return;
	}
	lua_gc(L, LUA_GCRESTART, -1);

	ui.subScriptSize = 16;
	ui.subScriptList = calloc(ui.subScriptSize, sizeof(sg_subscript_t*));

	sys_SetWorkDir(ui.scriptWorkDir);
	const char* base = strrchr(ui.scriptName, '/');
	err = luaL_loadfile(L, base ? base + 1 : ui.scriptName);
	if (err) {
		ui_DoError("Error loading", lua_tostring(L, -1));
		return;
	}
	sys_SetWorkDir(NULL);

	con_Printf("Running script...\n");
	for (int i = 0; i < ui.scriptArgc; i++) {
		lua_pushstring(L, ui.scriptArgv[i]);
	}
	lua_createtable(L, ui.scriptArgc - 1, 1);
	for (int i = 0; i < ui.scriptArgc; i++) {
		lua_pushstring(L, ui.scriptArgv[i]);
		lua_rawseti(L, -2, i);
	}
	lua_setglobal(L, "arg");
	ui_PCall(ui.scriptArgc, 0);

	if (!ui.didExit && !ui.restartFlag) {
		int extraArgs = ui_PushCallback("OnInit");
		if (extraArgs >= 0) {
			ui_PCall(extraArgs, 0);
		}
	}
	if (!ui.didExit && !ui.restartFlag) {
		int extraArgs = ui_PushCallback("OnFrame");
		if (extraArgs >= 0) {
			lua_pop(L, 1 + extraArgs);
		}
		else {
			con_Printf("\nScript didn't set frame callback, exiting...\n");
			js_exit(NULL);
			ui.didExit = true;
		}
	}
}

static void scriptShutdown(void)
{
	if (!ui.L) {
		return;
	}
	int extraArgs = ui_PushCallback("OnExit");
	if (extraArgs >= 0) {
		ui_PCall(extraArgs, 0);
	}
	for (unsigned i = 0; i < ui.subScriptSize; i++) {
		if (ui.subScriptList[i]) {
			ss_Free(ui.subScriptList[i]);
		}
	}
	free(ui.subScriptList);
	ui.subScriptList = NULL;
	ui.subScriptSize = 0;
	lua_close(ui.L);
	ui.L = NULL;
}

static void restartLoop(void)
{
	while (ui.restartFlag && !ui.didExit) {
		scriptShutdown();
		if (ui.rendererReady) {
			r_PurgeShaders();
		}
		scriptInit();
	}
}

/* Returns what the JavaScript loop should do next:
**   0  run the next frame at the next animation frame
**   1  the frame was skipped; try again in 100 ms (SimpleGraphic's Sleep(100))
**   2  the frame ran; wait 100 ms before the next one
**   3  the program has exited */
/* time OnFrame took in the last frame (for ?timing) */
static double luaWork;
EMSCRIPTEN_KEEPALIVE double pobweb_frame_lua(void)
{
	return luaWork;
}

static int frame(void)
{
	if (ui.didExit) {
		return 3;
	}
	con_ExecCommands(false);

	bool hasSubscript = false;
	for (unsigned i = 0; i < ui.subScriptSize; i++) {
		if (ui.subScriptList[i]) {
			hasSubscript = true;
			break;
		}
	}
	if (!ui.winVisible || ui.restartFlag || ui.didExit) {
		ui.framesSinceWindowHidden = 0;
	}
	else if (ui.framesSinceWindowHidden <= 10) {
		ui.framesSinceWindowHidden++;
	}
	else if (!ui.winActive && !ui.cursorOver && !ui.hasActiveCoroutine && !hasSubscript) {
		return 1;
	}

	if (ui.rendererReady) {
		r_BeginFrame();
		ui.cursorX = ui.pendingCursorX;
		ui.cursorY = ui.pendingCursorY;
	}

	ui.renderEnable = true;
	ui.frameSerial++;

	/* Sub scripts run on their own threads natively; here they share this
	** thread, using what the main script leaves of the display's frame time */
	static double lastStart, interval = 16.7, mainWork = 4.0;
	double start = js_now();
	if (lastStart > 0 && start - lastStart < 50.0) {
		double dt = start - lastStart < 16.7 ? start - lastStart : 16.7;
		interval += (dt - interval) * 0.1;
	}
	lastStart = start;
	double slice = interval * 0.8 - mainWork;
	ss_SetSlice(slice < 1.5 ? 1.5 : (slice > 12.0 ? 12.0 : slice));

	for (unsigned i = 0; i < ui.subScriptSize; i++) {
		if (ui.subScriptList[i]) {
			ss_Frame(ui.subScriptList[i]);
			if (ui.subScriptList && ui.subScriptList[i] && !ss_IsRunning(ui.subScriptList[i])) {
				ss_Free(ui.subScriptList[i]);
				ui.subScriptList[i] = NULL;
			}
		}
		if (ui.didExit) {
			break;
		}
	}

	double mainStart = js_now();
	if (!ui.didExit) {
		int extraArgs = ui_PushCallback("OnFrame");
		if (extraArgs >= 0) {
			ui_PCall(extraArgs, 0);
		}
	}

	ui.renderEnable = false;
	luaWork = js_now() - mainStart;

	if (ui.rendererReady) {
		r_SetDrawLayer(10000, 0);
		conui_Render();
		r_EndFrame();
	}
	double work = js_now() - mainStart;
	mainWork += ((work < 30.0 ? work : 30.0) - mainWork) * 0.2;

	int ret = 0;
	if (!ui.winActive && !ui.hasActiveCoroutine && !hasSubscript) {
		ret = 2;
	}

	restartLoop();
	return ui.didExit ? 3 : ret;
}

/* ==================== Input ==================== */

static void callKeyHandler(const char* hname, int key, bool dblclk)
{
	if (!ui.L || ui.didExit) return;
	int extraArgs = ui_PushCallback(hname);
	if (extraArgs < 0) {
		return;
	}
	if (key < 128) {
		lua_pushfstring(ui.L, "%c", key);
	}
	else {
		lua_pushstring(ui.L, ui_NameForKey(key));
	}
	lua_pushboolean(ui.L, dblclk);
	ui_PCall(2 + extraArgs, 0);
}

static void keyEvent(int key, int type)
{
	if (ui.rendererReady && conui_KeyEvent(key, type)) {
		return;
	}
	switch (type) {
	case KE_CHAR:
		callKeyHandler("OnChar", key, false);
		break;
	case KE_KEYDOWN:
	case KE_DBLCLK:
		callKeyHandler("OnKeyDown", key, type == KE_DBLCLK);
		break;
	case KE_KEYUP:
		switch (key) {
		case KEY_F10:
			/* ImGui debug overlay: not part of the browser build */
			break;
		case KEY_PAUSE:
			if (sys_IsKeyDown(KEY_SHIFT)) {
				break;
			}
			/* fall through */
		default:
			callKeyHandler("OnKeyUp", key, false);
			break;
		}
		break;
	}
}

/* ==================== Exports ==================== */

static bool initialised;

/* Starts the program. texMaxDim, texBC7, texS3TC and maxTexUnits describe the
** WebGL context. */
EMSCRIPTEN_KEEPALIVE int pobweb_init(const char* scriptName, const char* runtimePath, const char* userPath,
	int texMaxDim, int texBC7, int texS3TC, int maxTexUnits)
{
	memset(&ui, 0, sizeof(ui));
	ui.baseTime = js_now();
	ui.winVisible = true;
	ui.winActive = true;
	ui.cursorOver = true;
	r.texMaxDim = texMaxDim;
	r.texBC7 = texBC7 != 0;
	r.texS3TC = texS3TC != 0;
	r.maxTexUnits = maxTexUnits;
	if (r.winW == 0) {
		r.winW = r.fbW = 1280;
		r.winH = r.fbH = 720;
		r.dpiScale = 1.0f;
	}
	con_Init();

	ui.scriptName = sg_PathNormalize(scriptName);
	char* slash = strrchr(ui.scriptName, '/');
	ui.scriptPath = slash ? strndup(ui.scriptName, slash == ui.scriptName ? 1 : (size_t)(slash - ui.scriptName)) : sg_strdup(".");
	ui.scriptWorkDir = sg_strdup(ui.scriptPath);
	ui.runtimePath = sg_strdup(runtimePath);
	ui.userPath = userPath && *userPath ? sg_strdup(userPath) : NULL;
	ui.scriptArgc = 1;
	ui.scriptArgv = malloc(sizeof(char*));
	ui.scriptArgv[0] = sg_strdup(ui.scriptName);

	sys_SetWorkDir(NULL);
	scriptInit();
	restartLoop();
	con_ExecCommands(true);
	initialised = true;
	return ui.didExit ? 3 : 0;
}

EMSCRIPTEN_KEEPALIVE int pobweb_frame(void)
{
	if (!initialised) return 3;
	return frame();
}

/* Window state: size in CSS pixels, framebuffer size, device pixel ratio */
EMSCRIPTEN_KEEPALIVE void pobweb_set_window(int winW, int winH, int fbW, int fbH, float dpiScale)
{
	r.winW = winW;
	r.winH = winH;
	r.fbW = fbW;
	r.fbH = fbH;
	r.dpiScale = dpiScale;
	r_InvalidateFrame();
}

EMSCRIPTEN_KEEPALIVE void pobweb_set_focus(int visible, int active, int cursorOver)
{
	if (visible && !ui.winVisible) {
		r_InvalidateFrame();
	}
	ui.winVisible = visible != 0;
	ui.winActive = active != 0;
	ui.cursorOver = cursorOver != 0;
}

/* Cursor position in framebuffer pixels */
EMSCRIPTEN_KEEPALIVE void pobweb_set_cursor(int x, int y)
{
	ui.pendingCursorX = x;
	ui.pendingCursorY = y;
}

/* A key event. type is KE_*; for KE_KEYDOWN, KE_KEYUP and KE_DBLCLK of
** keys other than the mouse wheel the held key state is updated first. */
EMSCRIPTEN_KEEPALIVE void pobweb_key(int key, int type)
{
	if (!initialised || ui.didExit) return;
	if (type != KE_CHAR && key != KEY_MWHEELUP && key != KEY_MWHEELDOWN && key >= 0 && key < (int)sizeof(ui.heldKeyState)) {
		ui.heldKeyState[key] = type != KE_KEYUP;
	}
	keyEvent(key, type);
	restartLoop();
}

/* Releases all held keys (the window lost focus) */
EMSCRIPTEN_KEEPALIVE void pobweb_release_keys(void)
{
	for (int k = 0; k < (int)sizeof(ui.heldKeyState); k++) {
		if (ui.heldKeyState[k]) {
			ui.heldKeyState[k] = 0;
			if (initialised && !ui.didExit) {
				keyEvent(k, KE_KEYUP);
			}
		}
	}
	restartLoop();
}

/* The window is being closed: returns whether the script lets it close */
EMSCRIPTEN_KEEPALIVE int pobweb_can_exit(void)
{
	if (!initialised || ui.didExit || !ui.L) return 1;
	bool ret = true;
	int extraArgs = ui_PushCallback("CanExit");
	if (extraArgs >= 0) {
		ui_PCall(extraArgs, 1);
		ret = lua_toboolean(ui.L, -1) != 0;
		lua_pop(ui.L, 1);
	}
	return ret;
}

EMSCRIPTEN_KEEPALIVE void pobweb_shutdown(void)
{
	if (!initialised) return;
	scriptShutdown();
	initialised = false;
}

/* Lua memory in kB, for diagnostics */
EMSCRIPTEN_KEEPALIVE int pobweb_lua_memory(void)
{
	return ui.L ? lua_gc(ui.L, LUA_GCCOUNT, 0) : 0;
}

/* Forces the next frame to be drawn (the WebGL context was restored) */
EMSCRIPTEN_KEEPALIVE void pobweb_invalidate(void)
{
	r_InvalidateFrame();
}
