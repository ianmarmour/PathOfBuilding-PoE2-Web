/*
** Sub scripts (ui_subscript.cpp).
**
** SimpleGraphic runs each sub script on its own thread with its own Lua
** state. The browser build has one thread, so each sub script's state runs as
** a coroutine that the frame loop resumes for a time slice every frame
** (before OnFrame, where SimpleGraphic's SubScriptFrame runs):
**   - a count hook yields when the slice is used up, so a busy sub script
**     never holds up a frame;
**   - a network transfer (lcurl's perform) yields until the browser has
**     completed it, so the frame loop keeps running meanwhile;
**   - calls to functions in funcList are made in the main state right away
**     (SimpleGraphic's sub script thread blocks until the main thread makes
**     the call in its next SubScriptFrame; here the main state is idle while
**     a sub script runs, so the call can be made directly);
**   - calls to functions in subList are queued and delivered in the next
**     SubScriptFrame, as in SimpleGraphic.
*/
#include "sg.h"
#include "lualib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Total time sub scripts may run per frame */
/* Instructions between checks of the clock */
#define SS_HOOK_COUNT 1000

typedef struct ssTweenData_s {
	struct ssTweenData_s* next;
	enum { SS_NIL, SS_BOOLEAN, SS_NUM, SS_STRING } type;
	union {
		bool boolean;
		double num;
		struct {
			char* str;
			size_t len;
		} string;
	};
} ssTweenData_t;

typedef struct ssCall_s {
	struct ssCall_s* next;
	char* name;
	ssTweenData_t* data;
} ssCall_t;

struct sg_subscript_s {
	unsigned id;
	lua_State* L;           /* the sub script's state */
	lua_State* co;          /* the thread the script runs on */
	int nargs;              /* arguments waiting for the first resume */
	bool started;
	bool running;
	bool finished;
	bool inSlice;
	bool freePending;
	char* errorStr;
	ssCall_t* subCalls;
	ssCall_t** subCallsTail;
};

static sg_subscript_t* ss_current;
static double ss_deadline;
static char ss_ioMarker;

/* ==================== Tween data ==================== */

static ssTweenData_t* ssBuildData(lua_State* L, int start)
{
	ssTweenData_t* ret = NULL;
	ssTweenData_t** tail = &ret;
	int n = lua_gettop(L);
	for (int a = start; a <= n; a++) {
		ssTweenData_t* d = calloc(1, sizeof(ssTweenData_t));
		*tail = d;
		tail = &d->next;
		switch (lua_type(L, a)) {
		case LUA_TBOOLEAN:
			d->type = SS_BOOLEAN;
			d->boolean = lua_toboolean(L, a) != 0;
			break;
		case LUA_TNUMBER:
			d->type = SS_NUM;
			d->num = lua_tonumber(L, a);
			break;
		case LUA_TSTRING: {
			size_t len;
			const char* s = lua_tolstring(L, a, &len);
			d->type = SS_STRING;
			d->string.str = malloc(len + 1);
			memcpy(d->string.str, s, len + 1);
			d->string.len = len;
			break;
		}
		default:
			d->type = SS_NIL;
			break;
		}
	}
	lua_settop(L, start - 1);
	return ret;
}

static void ssWipeData(ssTweenData_t* list)
{
	while (list) {
		ssTweenData_t* d = list;
		list = d->next;
		if (d->type == SS_STRING) {
			free(d->string.str);
		}
		free(d);
	}
}

static int ssPushData(lua_State* L, ssTweenData_t* list)
{
	int numdat = 0;
	while (list) {
		ssTweenData_t* d = list;
		lua_checkstack(L, 1);
		switch (d->type) {
		case SS_NIL:
			lua_pushnil(L);
			break;
		case SS_BOOLEAN:
			lua_pushboolean(L, d->boolean);
			break;
		case SS_NUM:
			lua_pushnumber(L, d->num);
			break;
		case SS_STRING:
			lua_pushlstring(L, d->string.str, d->string.len);
			free(d->string.str);
			break;
		}
		list = d->next;
		free(d);
		numdat++;
	}
	return numdat;
}

static bool isTweenType(lua_State* L, int i)
{
	return lua_isnil(L, i) || lua_isboolean(L, i) || lua_isnumber(L, i) || lua_isstring(L, i);
}

/* ==================== Sub script API ==================== */

static sg_subscript_t* getSS(lua_State* L)
{
	lua_rawgeti(L, LUA_REGISTRYINDEX, 0);
	sg_subscript_t* ss = lua_touserdata(L, -1);
	lua_pop(L, 1);
	return ss;
}

static void flushSubCalls(sg_subscript_t* ss)
{
	ssCall_t* calls = ss->subCalls;
	ss->subCalls = NULL;
	ss->subCallsTail = &ss->subCalls;
	while (calls) {
		ssCall_t* call = calls;
		calls = call->next;
		if (ui.L && !ui.didExit) {
			int extraArgs = ui_PushCallback("OnSubCall");
			if (extraArgs >= 0) {
				lua_pushstring(ui.L, call->name);
				int numdat = ssPushData(ui.L, call->data);
				ui_PCall(extraArgs + numdat + 1, 0);
				call->data = NULL;
			}
		}
		ssWipeData(call->data);
		free(call->name);
		free(call);
	}
}

static int l_SubScriptFunc(lua_State* L)
{
	sg_subscript_t* ss = getSS(L);
	int n = lua_gettop(L);
	const char* funcName = lua_tostring(L, lua_upvalueindex(1));
	for (int i = 1; i <= n; i++) {
		ui_LAssert(L, isTweenType(L, i),
			"%s() argument %d: only nil, boolean, number and string can be passed to the main script", funcName, i);
	}
	ssTweenData_t* args = ssBuildData(L, 1);
	/* Calls queued earlier are delivered first, as SubScriptFrame does */
	flushSubCalls(ss);
	ssTweenData_t* rets = NULL;
	if (ui.L && !ui.didExit) {
		lua_State* M = ui.L;
		int retStart = lua_gettop(M) + 1;
		int extraArgs = ui_PushCallback("OnSubCall");
		if (extraArgs >= 0) {
			lua_pushstring(M, funcName);
			int numdat = ssPushData(M, args);
			args = NULL;
			ui_PCall(extraArgs + numdat + 1, LUA_MULTRET);
			bool doRet = true;
			int top = lua_gettop(M);
			for (int i = retStart; i <= top; i++) {
				if (!isTweenType(M, i)) {
					char msg[128];
					snprintf(msg, sizeof(msg), "OnSubCall() return %d: only nil, boolean, number and string can be returned to sub script", i - retStart + 1);
					ui_DoError("Runtime error in", msg);
					doRet = false;
				}
			}
			if (doRet) {
				rets = ssBuildData(M, retStart);
			}
			else {
				lua_settop(M, retStart - 1);
			}
		}
	}
	ssWipeData(args);
	if (ss->freePending) {
		ssWipeData(rets);
		return luaL_error(L, "sub script aborted");
	}
	return ssPushData(L, rets);
}

static int l_SubScriptSub(lua_State* L)
{
	sg_subscript_t* ss = getSS(L);
	int n = lua_gettop(L);
	const char* subName = lua_tostring(L, lua_upvalueindex(1));
	for (int i = 1; i <= n; i++) {
		ui_LAssert(L, isTweenType(L, i),
			"%s() argument %d: only nil, boolean, number and string can be passed to the main script", subName, i);
	}
	ssCall_t* call = calloc(1, sizeof(ssCall_t));
	call->name = sg_strdup(subName);
	call->data = ssBuildData(L, 1);
	*ss->subCallsTail = call;
	ss->subCallsTail = &call->next;
	return 0;
}

static int l_os_exit(lua_State* L)
{
	(void)L;
	return 0;
}

static void parseSubScriptList(lua_State* L, const char* clist, lua_CFunction func)
{
	char* list = sg_strdup(clist);
	char* save = NULL;
	for (char* tok = strtok_r(list, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
		lua_pushstring(L, tok);
		lua_pushcclosure(L, func, 1);
		lua_setglobal(L, tok);
	}
	free(list);
}

static int l_panicFunc(lua_State* L)
{
	char buf[4096];
	snprintf(buf, sizeof(buf), "Unprotected Lua error:\n%s", lua_tostring(L, -1));
	js_exit(buf);
	abort();
	return 0;
}

/* Yields when the time slice is used up. Only the sub script's own thread
** yields: a coroutine the script created must not see extra yields. */
static void l_hookSlice(lua_State* L, lua_Debug* ar)
{
	(void)ar;
	if (ss_current && L == ss_current->co && js_now() >= ss_deadline && lua_isyieldable(L)) {
		lua_yield(L, 0);
	}
}

/* ==================== Yielding for I/O (used by lcurl) ==================== */

bool ss_CanYield(lua_State* L)
{
	return ss_current && L == ss_current->co && lua_isyieldable(L);
}

int ss_YieldIO(lua_State* L, lua_KContext ctx, lua_KFunction k)
{
	lua_pushlightuserdata(L, &ss_ioMarker);
	return lua_yieldk(L, 1, ctx, k);
}

/* ==================== Sub script class ==================== */


sg_subscript_t* ss_Start(lua_State* mainL, unsigned id, int* err)
{
	*err = 0;
	sg_subscript_t* ss = calloc(1, sizeof(sg_subscript_t));
	ss->id = id;
	ss->subCallsTail = &ss->subCalls;
	lua_State* L = luaL_newstate();
	if (!L) {
		free(ss);
		return NULL;
	}
	ss->L = L;
	lua_atpanic(L, l_panicFunc);
	lua_pushlightuserdata(L, ss);
	lua_rawseti(L, LUA_REGISTRYINDEX, 0);

	lua_gc(L, LUA_GCSTOP, 0);
	ui_OpenLibs(L);
	lua_getglobal(L, "os");
	lua_pushcfunction(L, l_os_exit);
	lua_setfield(L, -2, "exit");
	lua_pop(L, 1);
	parseSubScriptList(L, lua_tostring(mainL, 2), l_SubScriptFunc);
	parseSubScriptList(L, lua_tostring(mainL, 3), l_SubScriptSub);
	lua_gc(L, LUA_GCRESTART, -1);

	size_t len;
	const char* text = lua_tolstring(mainL, 1, &len);
	if (luaL_loadbuffer(L, text, len, text)) {
		lua_pushstring(mainL, lua_tostring(L, -1));
		lua_close(L);
		free(ss);
		*err = 1;
		return NULL;
	}
	ss->co = lua_newthread(L);
	lua_pushvalue(L, -1);
	lua_rawsetp(L, LUA_REGISTRYINDEX, ss);   /* keep the thread alive */
	lua_insert(L, -2);
	lua_xmove(L, ss->co, 1);                /* the chunk */
	lua_pop(L, 1);
	ss->nargs = ssPushData(ss->co, ssBuildData(mainL, 4));
	lua_sethook(ss->co, l_hookSlice, LUA_MASKCOUNT, SS_HOOK_COUNT);
	ss->running = true;
	return ss;
}

/* Runs the script until the deadline, its next wait for I/O, or its end */
static void runSlice(sg_subscript_t* ss)
{
	ss_current = ss;
	ss->inSlice = true;
	sys_SetWorkDir(NULL);
	for (;;) {
		int nres = 0;
		int nargs = ss->started ? 0 : ss->nargs;
		ss->started = true;
		int status = lua_resume(ss->co, ss->L, nargs, &nres);
		if (status == LUA_YIELD) {
			bool io = nres == 1 && lua_touserdata(ss->co, -1) == &ss_ioMarker;
			lua_pop(ss->co, nres);
			if (io || ss->freePending || ui.didExit || js_now() >= ss_deadline) {
				break;
			}
			continue;
		}
		if (status != LUA_OK) {
			const char* msg = lua_tostring(ss->co, -1);
			if (!msg) {
				msg = lua_pushfstring(ss->co, "(error object is a %s value)", luaL_typename(ss->co, -1));
			}
			luaL_traceback(ss->L, ss->co, msg, 0);
			ss->errorStr = sg_strdup(lua_tostring(ss->L, -1));
			lua_pop(ss->L, 1);
		}
		ss->finished = true;
		break;
	}
	ss->inSlice = false;
	ss_current = NULL;
}

/* Time per frame that all sub scripts share; see ss_SetSlice */
static double ss_sliceMs = 4.0;
static double frameBudgetEnd;
static unsigned frameBudgetSerial = (unsigned)-1;

void ss_SetSlice(double ms)
{
	ss_sliceMs = ms;
}

void ss_Frame(sg_subscript_t* ss)
{
	/* All sub scripts share one slice per frame */
	if (ss->running && !ss->finished) {
		double now = js_now();
		if (frameBudgetSerial != ui.frameSerial) {
			frameBudgetSerial = ui.frameSerial;
			frameBudgetEnd = now + ss_sliceMs;
		}
		/* Each script gets at least a short slice, so an I/O wait completes */
		ss_deadline = frameBudgetEnd > now + 0.5 ? frameBudgetEnd : now + 0.5;
		runSlice(ss);
	}
	if (ss->freePending) {
		ss->freePending = false;
		ss_Free(ss);
		return;
	}
	if (ss->running) {
		flushSubCalls(ss);
	}
	if (ss->finished && !ui.didExit) {
		ss->running = false;
		ss->finished = false;
		if (ss->errorStr) {
			int extraArgs = ui_PushCallback("OnSubError");
			if (extraArgs >= 0) {
				lua_pushlightuserdata(ui.L, (void*)(uintptr_t)ss->id);
				lua_pushstring(ui.L, ss->errorStr);
				ui_PCall(extraArgs + 2, 0);
			}
			free(ss->errorStr);
			ss->errorStr = NULL;
		}
		else {
			int extraArgs = ui_PushCallback("OnSubFinished");
			if (extraArgs >= 0) {
				lua_State* co = ss->co;
				int n = lua_gettop(co);
				for (int i = 1; i <= n; i++) {
					if (!isTweenType(co, i)) {
						char msg[128];
						snprintf(msg, sizeof(msg), "Subscript return %d: only nil, boolean, number and string can be returned from sub script", i);
						ui_DoError("Runtime error in", msg);
						lua_settop(co, 0);
						break;
					}
				}
				lua_pushlightuserdata(ui.L, (void*)(uintptr_t)ss->id);
				ui_PCall(extraArgs + 1 + ssPushData(ui.L, ssBuildData(co, 1)), 0);
			}
		}
	}
}

bool ss_IsRunning(sg_subscript_t* ss)
{
	return ss->running;
}

size_t ss_GetScriptMemory(sg_subscript_t* ss)
{
	return ss->running ? (size_t)lua_gc(ss->L, LUA_GCCOUNT, 0) : 0;
}

void ss_Free(sg_subscript_t* ss)
{
	if (!ss) return;
	if (ss->inSlice) {
		/* Aborted from a call the script made into the main state: the
		** script is unwound when that call returns */
		ss->freePending = true;
		return;
	}
	while (ss->subCalls) {
		ssCall_t* call = ss->subCalls;
		ss->subCalls = call->next;
		ssWipeData(call->data);
		free(call->name);
		free(call);
	}
	free(ss->errorStr);
	if (ss->L) {
		lua_close(ss->L);
	}
	free(ss);
}

bool ss_AnyBusy(void)
{
	for (unsigned i = 0; i < ui.subScriptSize; i++) {
		if (ui.subScriptList[i]) return true;
	}
	return false;
}
