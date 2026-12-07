/*
** lcurl (github.com/Lua-cURL/Lua-cURLv3) for the browser: the subset of the
** "easy" interface that Path of Building uses, carried out with fetch().
**
** perform() starts the request and, in a sub script, yields until the
** browser completes it, so the frame loop keeps running (natively the sub
** script's thread blocks in curl_easy_perform). Elsewhere it falls back to
** a synchronous request.
**
** Differences that a browser imposes: requests are subject to CORS; the
** proxy, IP resolve and TLS verification options have no effect; the
** response arrives in one write callback; and with redirects not followed,
** a redirect is still followed and INFO_REDIRECT_URL reports where it led.
*/
#include "sg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

/* CURLoption values (curl.h) */
enum {
	OPT_TIMEOUT = 13,
	OPT_NOBODY = 44,
	OPT_POST = 47,
	OPT_FOLLOWLOCATION = 52,
	OPT_SSL_VERIFYPEER = 64,
	OPT_CONNECTTIMEOUT = 78,
	OPT_HTTPGET = 80,
	OPT_SSL_VERIFYHOST = 81,
	OPT_IPRESOLVE = 113,
	OPT_URL = 10002,
	OPT_PROXY = 10004,
	OPT_POSTFIELDS = 10015,
	OPT_REFERER = 10016,
	OPT_USERAGENT = 10018,
	OPT_COOKIE = 10022,
	OPT_HTTPHEADER = 10023,
	OPT_CUSTOMREQUEST = 10036,
	OPT_ACCEPT_ENCODING = 10102,
	OPT_WRITEFUNCTION = 20011,
	OPT_HEADERFUNCTION = 20079,
};

/* CURLINFO values */
enum {
	INFO_EFFECTIVE_URL = 0x100000 + 1,
	INFO_RESPONSE_CODE = 0x200000 + 2,
	INFO_SIZE_DOWNLOAD = 0x300000 + 8,
	INFO_CONTENT_TYPE = 0x100000 + 18,
	INFO_REDIRECT_URL = 0x100000 + 31,
};

/* CURLcode values */
enum {
	E_OK = 0,
	E_UNSUPPORTED_PROTOCOL = 1,
	E_URL_MALFORMAT = 3,
	E_COULDNT_RESOLVE_HOST = 6,
	E_COULDNT_CONNECT = 7,
	E_WRITE_ERROR = 23,
	E_ABORTED_BY_CALLBACK = 42,
};

#define EASY_META "LcURL Easy"
#define ERROR_META "LcURL Error"

typedef struct {
	char* url;
	char* customRequest;
	bool post;
	bool nobody;
	char* postData;
	size_t postLen;
	bool hasPostData;
	char* headers;          /* "Name: value\n" lines */
	char* userAgent;
	bool follow;
	bool safe;
	bool closed;
	int reqId;
	/* Results */
	int responseCode;
	char* effectiveUrl;
	char* redirectUrl;
	char* contentType;
	double sizeDownload;
} easy_t;

/* Uservalue slots of the easy object */
enum { UV_WRITE = 1, UV_WRITECTX, UV_HEADER, UV_HEADERCTX, UV_N };

static void setStr(char** p, const char* s)
{
	free(*p);
	*p = s ? sg_strdup(s) : NULL;
}

/* ==================== Errors ==================== */

typedef struct {
	int no;
	char msg[256];
} curlError_t;

static const char* errorName(int no)
{
	switch (no) {
	case E_OK: return "OK";
	case E_UNSUPPORTED_PROTOCOL: return "UNSUPPORTED_PROTOCOL";
	case E_URL_MALFORMAT: return "URL_MALFORMAT";
	case E_COULDNT_RESOLVE_HOST: return "COULDNT_RESOLVE_HOST";
	case E_COULDNT_CONNECT: return "COULDNT_CONNECT";
	case E_WRITE_ERROR: return "WRITE_ERROR";
	case E_ABORTED_BY_CALLBACK: return "ABORTED_BY_CALLBACK";
	default: return "UNKNOWN";
	}
}

static const char* errorText(int no)
{
	switch (no) {
	case E_OK: return "No error";
	case E_UNSUPPORTED_PROTOCOL: return "Unsupported protocol";
	case E_URL_MALFORMAT: return "URL using bad/illegal format or missing URL";
	case E_COULDNT_RESOLVE_HOST: return "Couldn't resolve host name";
	case E_COULDNT_CONNECT: return "Couldn't connect to server";
	case E_WRITE_ERROR: return "Failed writing received data to disk/application";
	case E_ABORTED_BY_CALLBACK: return "Operation was aborted by an application callback";
	default: return "Unknown error";
	}
}

static void pushError(lua_State* L, int no, const char* detail)
{
	curlError_t* err = lua_newuserdatauv(L, sizeof(curlError_t), 0);
	err->no = no;
	if (detail && *detail) {
		snprintf(err->msg, sizeof(err->msg), "%s (%s)", errorText(no), detail);
	}
	else {
		snprintf(err->msg, sizeof(err->msg), "%s", errorText(no));
	}
	luaL_setmetatable(L, ERROR_META);
}

static curlError_t* checkError(lua_State* L)
{
	return luaL_checkudata(L, 1, ERROR_META);
}

static int l_errorMsg(lua_State* L)
{
	lua_pushstring(L, checkError(L)->msg);
	return 1;
}

static int l_errorNo(lua_State* L)
{
	lua_pushinteger(L, checkError(L)->no);
	return 1;
}

static int l_errorName(lua_State* L)
{
	lua_pushstring(L, errorName(checkError(L)->no));
	return 1;
}

static int l_errorCategory(lua_State* L)
{
	checkError(L);
	lua_pushliteral(L, "CURL-EASY");
	return 1;
}

static int l_errorToString(lua_State* L)
{
	curlError_t* err = checkError(L);
	lua_pushfstring(L, "[CURL-EASY][%s] %s (%d)", errorName(err->no), err->msg, err->no);
	return 1;
}

/* Fails the calling method as lcurl does: nil, err in lcurl.safe, an error
** otherwise */
static int failWith(lua_State* L, easy_t* e, int no, const char* detail)
{
	if (e->safe) {
		lua_pushnil(L);
		pushError(L, no, detail);
		return 2;
	}
	pushError(L, no, detail);
	return lua_error(L);
}

/* ==================== Easy object ==================== */

static easy_t* checkEasy(lua_State* L)
{
	easy_t* e = luaL_checkudata(L, 1, EASY_META);
	luaL_argcheck(L, !e->closed, 1, "LcURL Easy object is closed");
	return e;
}

static void cancelRequest(easy_t* e)
{
	if (e->reqId) {
		js_fetch_free(e->reqId);
		e->reqId = 0;
	}
}

static void freeEasy(easy_t* e)
{
	cancelRequest(e);
	setStr(&e->url, NULL);
	setStr(&e->customRequest, NULL);
	free(e->postData);
	e->postData = NULL;
	setStr(&e->headers, NULL);
	setStr(&e->userAgent, NULL);
	setStr(&e->effectiveUrl, NULL);
	setStr(&e->redirectUrl, NULL);
	setStr(&e->contentType, NULL);
	e->closed = true;
}

static int newEasy(lua_State* L, bool safe)
{
	easy_t* e = lua_newuserdatauv(L, sizeof(easy_t), UV_N - 1);
	memset(e, 0, sizeof(*e));
	e->safe = safe;
	luaL_setmetatable(L, EASY_META);
	return 1;
}

static int l_easySafe(lua_State* L)
{
	return newEasy(L, true);
}

static int l_easyUnsafe(lua_State* L)
{
	return newEasy(L, false);
}

static int l_easyClose(lua_State* L)
{
	easy_t* e = luaL_checkudata(L, 1, EASY_META);
	if (!e->closed) {
		freeEasy(e);
	}
	return 0;
}

/* Stores a callback: a function (with an optional context passed as its
** first argument), or an object whose write/header method is called */
static void setCallback(lua_State* L, int fnIdx, int slot, int ctxSlot, const char* method)
{
	if (lua_isfunction(L, fnIdx)) {
		lua_pushvalue(L, fnIdx);
		lua_setiuservalue(L, 1, slot);
		lua_pushvalue(L, fnIdx + 1);
		lua_setiuservalue(L, 1, ctxSlot);
	}
	else if (lua_isnoneornil(L, fnIdx)) {
		lua_pushnil(L);
		lua_setiuservalue(L, 1, slot);
		lua_pushnil(L);
		lua_setiuservalue(L, 1, ctxSlot);
	}
	else {
		/* writer object: call obj:method(data) */
		lua_getfield(L, fnIdx, method);
		luaL_argcheck(L, lua_isfunction(L, -1), fnIdx, "function or object with a write method expected");
		lua_setiuservalue(L, 1, slot);
		lua_pushvalue(L, fnIdx);
		lua_setiuservalue(L, 1, ctxSlot);
	}
}

static void setHeaders(lua_State* L, easy_t* e, int idx)
{
	luaL_Buffer b;
	luaL_buffinit(L, &b);
	if (lua_istable(L, idx)) {
		int n = (int)lua_rawlen(L, idx);
		for (int i = 1; i <= n; i++) {
			lua_rawgeti(L, idx, i);
			const char* s = lua_tostring(L, -1);
			if (s) {
				lua_pushstring(L, s);
				lua_remove(L, -2);
				luaL_addvalue(&b);
				luaL_addchar(&b, '\n');
			}
			else {
				lua_pop(L, 1);
			}
		}
	}
	luaL_pushresult(&b);
	setStr(&e->headers, lua_tostring(L, -1));
	lua_pop(L, 1);
}

static bool optBool(lua_State* L, int idx)
{
	if (lua_isboolean(L, idx)) {
		return lua_toboolean(L, idx) != 0;
	}
	return lua_tonumber(L, idx) != 0;
}

static void doSetopt(lua_State* L, easy_t* e, int opt, int idx)
{
	switch (opt) {
	case OPT_URL:
		setStr(&e->url, luaL_checkstring(L, idx));
		break;
	case OPT_POST:
		e->post = optBool(L, idx);
		break;
	case OPT_HTTPGET:
		if (optBool(L, idx)) {
			e->post = false;
			e->nobody = false;
		}
		break;
	case OPT_NOBODY:
		e->nobody = optBool(L, idx);
		break;
	case OPT_POSTFIELDS: {
		size_t len;
		const char* s = luaL_checklstring(L, idx, &len);
		free(e->postData);
		e->postData = malloc(len + 1);
		memcpy(e->postData, s, len + 1);
		e->postLen = len;
		e->hasPostData = true;
		e->post = true;
		break;
	}
	case OPT_USERAGENT:
		setStr(&e->userAgent, luaL_checkstring(L, idx));
		break;
	case OPT_HTTPHEADER:
		setHeaders(L, e, idx);
		break;
	case OPT_CUSTOMREQUEST:
		setStr(&e->customRequest, lua_tostring(L, idx));
		break;
	case OPT_FOLLOWLOCATION:
		e->follow = optBool(L, idx);
		break;
	case OPT_WRITEFUNCTION:
		setCallback(L, idx, UV_WRITE, UV_WRITECTX, "write");
		break;
	case OPT_HEADERFUNCTION:
		setCallback(L, idx, UV_HEADER, UV_HEADERCTX, "header");
		break;
	default:
		/* OPT_ACCEPT_ENCODING (the browser negotiates), OPT_IPRESOLVE,
		** OPT_PROXY, OPT_SSL_*, timeouts...: no effect in a browser */
		break;
	}
}

static int l_easySetopt(lua_State* L)
{
	easy_t* e = checkEasy(L);
	if (lua_istable(L, 2)) {
		/* setopt{ [OPT_X] = v, ... } */
		lua_pushnil(L);
		while (lua_next(L, 2)) {
			if (lua_isnumber(L, -2)) {
				int top = lua_gettop(L);
				doSetopt(L, e, (int)lua_tointeger(L, -2), top);
				lua_settop(L, top);
			}
			lua_pop(L, 1);
		}
	}
	else {
		doSetopt(L, e, (int)luaL_checkinteger(L, 2), 3);
	}
	lua_settop(L, 1);
	return 1;
}

static int l_easySetoptWritefunction(lua_State* L)
{
	checkEasy(L);
	setCallback(L, 2, UV_WRITE, UV_WRITECTX, "write");
	lua_settop(L, 1);
	return 1;
}

static int l_easySetoptHeaderfunction(lua_State* L)
{
	checkEasy(L);
	setCallback(L, 2, UV_HEADER, UV_HEADERCTX, "header");
	lua_settop(L, 1);
	return 1;
}

/* setopt_<name>(value): the generic form, by option name */
static const struct {
	const char* name;
	int opt;
} optNames[] = {
	{ "url", OPT_URL },
	{ "post", OPT_POST },
	{ "httpget", OPT_HTTPGET },
	{ "nobody", OPT_NOBODY },
	{ "postfields", OPT_POSTFIELDS },
	{ "useragent", OPT_USERAGENT },
	{ "httpheader", OPT_HTTPHEADER },
	{ "customrequest", OPT_CUSTOMREQUEST },
	{ "followlocation", OPT_FOLLOWLOCATION },
	{ "accept_encoding", OPT_ACCEPT_ENCODING },
	{ "ipresolve", OPT_IPRESOLVE },
	{ "proxy", OPT_PROXY },
	{ "ssl_verifypeer", OPT_SSL_VERIFYPEER },
	{ "ssl_verifyhost", OPT_SSL_VERIFYHOST },
	{ "timeout", OPT_TIMEOUT },
	{ "connecttimeout", OPT_CONNECTTIMEOUT },
	{ "referer", OPT_REFERER },
	{ "cookie", OPT_COOKIE },
	{ NULL, 0 },
};

static int l_easySetoptNamed(lua_State* L)
{
	easy_t* e = checkEasy(L);
	doSetopt(L, e, (int)lua_tointeger(L, lua_upvalueindex(1)), 2);
	lua_settop(L, 1);
	return 1;
}

static int l_easyEscape(lua_State* L)
{
	checkEasy(L);
	size_t len;
	const char* s = luaL_checklstring(L, 2, &len);
	luaL_Buffer b;
	luaL_buffinit(L, &b);
	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)s[i];
		if (isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') {
			luaL_addchar(&b, (char)c);
		}
		else {
			char hex[4];
			snprintf(hex, sizeof(hex), "%%%02X", c);
			luaL_addstring(&b, hex);
		}
	}
	luaL_pushresult(&b);
	return 1;
}

static int l_easyUnescape(lua_State* L)
{
	checkEasy(L);
	size_t len;
	const char* s = luaL_checklstring(L, 2, &len);
	luaL_Buffer b;
	luaL_buffinit(L, &b);
	for (size_t i = 0; i < len; i++) {
		if (s[i] == '%' && i + 2 < len && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
			char hex[3] = { s[i + 1], s[i + 2], 0 };
			luaL_addchar(&b, (char)strtol(hex, NULL, 16));
			i += 2;
		}
		else {
			luaL_addchar(&b, s[i]);
		}
	}
	luaL_pushresult(&b);
	return 1;
}

/* ==================== Callbacks ==================== */

/* Calls the write or header callback with data. Returns false if the
** callback asked to abort the transfer. Errors raised by the callback
** propagate, as lcurl re-raises them from perform(). */
static bool invokeCallback(lua_State* L, int slot, int ctxSlot, const char* data, size_t len)
{
	int top = lua_gettop(L);
	if (lua_getiuservalue(L, 1, slot) != LUA_TFUNCTION) {
		lua_settop(L, top);
		return true;
	}
	int nargs = 1;
	if (lua_getiuservalue(L, 1, ctxSlot) == LUA_TNIL) {
		lua_pop(L, 1);
		nargs = 0;
	}
	lua_pushlstring(L, data, len);
	nargs++;
	lua_call(L, nargs, LUA_MULTRET);
	bool ok = true;
	if (lua_gettop(L) > top) {
		int r = top + 1;
		if (lua_isnil(L, r)) {
			/* nil continues; nil, err aborts */
			ok = lua_gettop(L) == r;
		}
		else if (lua_isboolean(L, r)) {
			ok = lua_toboolean(L, r) != 0;
		}
		else if (lua_type(L, r) == LUA_TNUMBER) {
			ok = (size_t)lua_tonumber(L, r) == len;
		}
	}
	lua_settop(L, top);
	return ok;
}

/* ==================== perform ==================== */

static int finishPerform(lua_State* L, easy_t* e)
{
	int state = js_fetch_poll(e->reqId);
	if (state < 0) {
		char* err = js_fetch_error(e->reqId);
		cancelRequest(e);
		int code = E_COULDNT_CONNECT;
		if (err && !strncmp(err, "URL:", 4)) {
			code = E_URL_MALFORMAT;
		}
		lua_pushstring(L, err ? err : "");
		free(err);
		const char* detail = lua_tostring(L, -1);
		int ret = failWith(L, e, code, detail);
		return ret;
	}
	e->responseCode = js_fetch_status(e->reqId);
	char* finalUrl = js_fetch_url(e->reqId);
	setStr(&e->effectiveUrl, finalUrl ? finalUrl : e->url);
	setStr(&e->redirectUrl, NULL);
	if (finalUrl && e->url && strcmp(finalUrl, e->url) != 0) {
		setStr(&e->redirectUrl, finalUrl);
	}
	free(finalUrl);
	char* headers = js_fetch_headers(e->reqId);
	size_t bodyLen = 0;
	uint8_t* body = js_fetch_body(e->reqId, &bodyLen);
	cancelRequest(e);
	e->sizeDownload = (double)bodyLen;

	/* Keep the data on the Lua stack so an error in a callback frees it */
	lua_pushstring(L, headers ? headers : "");
	free(headers);
	int headersIdx = lua_gettop(L);
	lua_pushlstring(L, (const char*)(body ? body : (uint8_t*)""), bodyLen);
	free(body);
	int bodyIdx = lua_gettop(L);

	setStr(&e->contentType, NULL);
	const char* h = lua_tostring(L, headersIdx);
	while (*h) {
		const char* eol = strstr(h, "\r\n");
		size_t lineLen = eol ? (size_t)(eol - h) + 2 : strlen(h);
		if (!strncasecmp(h, "content-type:", 13)) {
			const char* v = h + 13;
			while (*v == ' ') v++;
			size_t vlen = (size_t)((eol ? eol : h + lineLen) - v);
			char* ct = malloc(vlen + 1);
			memcpy(ct, v, vlen);
			ct[vlen] = 0;
			free(e->contentType);
			e->contentType = ct;
		}
		if (!invokeCallback(L, UV_HEADER, UV_HEADERCTX, h, lineLen)) {
			return failWith(L, e, E_WRITE_ERROR, NULL);
		}
		h += lineLen;
	}
	size_t len;
	const char* data = lua_tolstring(L, bodyIdx, &len);
	if (len && !e->nobody && !invokeCallback(L, UV_WRITE, UV_WRITECTX, data, len)) {
		return failWith(L, e, E_WRITE_ERROR, NULL);
	}
	lua_settop(L, 1);
	return 1;
}

static int performK(lua_State* L, int status, lua_KContext ctx)
{
	(void)status;
	(void)ctx;
	easy_t* e = luaL_checkudata(L, 1, EASY_META);
	if (e->closed || !e->reqId) {
		return failWith(L, e, E_ABORTED_BY_CALLBACK, "transfer cancelled");
	}
	if (js_fetch_poll(e->reqId) == 0) {
		return ss_YieldIO(L, 0, performK);
	}
	return finishPerform(L, e);
}

static int l_easyPerform(lua_State* L)
{
	easy_t* e = checkEasy(L);
	lua_settop(L, 1);
	if (!e->url || !*e->url) {
		return failWith(L, e, E_URL_MALFORMAT, NULL);
	}
	cancelRequest(e);
	const char* method = e->customRequest ? e->customRequest : e->nobody ? "HEAD" : e->post ? "POST" : "GET";
	/* curl's default content type for POSTFIELDS */
	luaL_Buffer b;
	luaL_buffinit(L, &b);
	if (e->headers) {
		luaL_addstring(&b, e->headers);
	}
	if (e->post && e->hasPostData && !(e->headers && strcasestr(e->headers, "content-type:"))) {
		luaL_addstring(&b, "Content-Type: application/x-www-form-urlencoded\n");
	}
	luaL_pushresult(&b);
	const char* headers = lua_tostring(L, -1);
	e->reqId = js_fetch(e->url, method, headers, (const uint8_t*)e->postData, e->hasPostData ? e->postLen : 0, e->follow, e->userAgent);
	lua_pop(L, 1);
	if (e->reqId <= 0) {
		e->reqId = 0;
		return failWith(L, e, E_UNSUPPORTED_PROTOCOL, NULL);
	}
	if (ss_CanYield(L)) {
		return ss_YieldIO(L, 0, performK);
	}
	js_fetch_sync(e->reqId);
	return finishPerform(L, e);
}

static int l_easyGetinfo(lua_State* L)
{
	easy_t* e = checkEasy(L);
	int info = (int)luaL_checkinteger(L, 2);
	switch (info) {
	case INFO_RESPONSE_CODE:
		lua_pushinteger(L, e->responseCode);
		return 1;
	case INFO_SIZE_DOWNLOAD:
		lua_pushnumber(L, e->sizeDownload);
		return 1;
	case INFO_EFFECTIVE_URL:
		lua_pushstring(L, e->effectiveUrl ? e->effectiveUrl : e->url);
		return 1;
	case INFO_REDIRECT_URL:
		lua_pushstring(L, e->redirectUrl);
		return 1;
	case INFO_CONTENT_TYPE:
		lua_pushstring(L, e->contentType);
		return 1;
	default:
		lua_pushnil(L);
		return 1;
	}
}

static int l_easyGetinfoNamed(lua_State* L)
{
	lua_settop(L, 1);
	lua_pushvalue(L, lua_upvalueindex(1));
	return l_easyGetinfo(L);
}

static int l_easyReset(lua_State* L)
{
	easy_t* e = checkEasy(L);
	bool safe = e->safe;
	freeEasy(e);
	memset(e, 0, sizeof(*e));
	e->safe = safe;
	for (int i = 1; i < UV_N; i++) {
		lua_pushnil(L);
		lua_setiuservalue(L, 1, i);
	}
	lua_settop(L, 1);
	return 1;
}

static int l_easyToString(lua_State* L)
{
	lua_pushfstring(L, EASY_META " (%p)", lua_touserdata(L, 1));
	return 1;
}

/* ==================== Module ==================== */

static const struct {
	const char* name;
	int value;
} constants[] = {
	{ "OPT_URL", OPT_URL },
	{ "OPT_POST", OPT_POST },
	{ "OPT_HTTPGET", OPT_HTTPGET },
	{ "OPT_NOBODY", OPT_NOBODY },
	{ "OPT_POSTFIELDS", OPT_POSTFIELDS },
	{ "OPT_USERAGENT", OPT_USERAGENT },
	{ "OPT_HTTPHEADER", OPT_HTTPHEADER },
	{ "OPT_CUSTOMREQUEST", OPT_CUSTOMREQUEST },
	{ "OPT_FOLLOWLOCATION", OPT_FOLLOWLOCATION },
	{ "OPT_ACCEPT_ENCODING", OPT_ACCEPT_ENCODING },
	{ "OPT_IPRESOLVE", OPT_IPRESOLVE },
	{ "OPT_PROXY", OPT_PROXY },
	{ "OPT_SSL_VERIFYPEER", OPT_SSL_VERIFYPEER },
	{ "OPT_SSL_VERIFYHOST", OPT_SSL_VERIFYHOST },
	{ "OPT_TIMEOUT", OPT_TIMEOUT },
	{ "OPT_CONNECTTIMEOUT", OPT_CONNECTTIMEOUT },
	{ "OPT_REFERER", OPT_REFERER },
	{ "OPT_COOKIE", OPT_COOKIE },
	{ "OPT_WRITEFUNCTION", OPT_WRITEFUNCTION },
	{ "OPT_HEADERFUNCTION", OPT_HEADERFUNCTION },
	{ "INFO_EFFECTIVE_URL", INFO_EFFECTIVE_URL },
	{ "INFO_RESPONSE_CODE", INFO_RESPONSE_CODE },
	{ "INFO_SIZE_DOWNLOAD", INFO_SIZE_DOWNLOAD },
	{ "INFO_CONTENT_TYPE", INFO_CONTENT_TYPE },
	{ "INFO_REDIRECT_URL", INFO_REDIRECT_URL },
	{ "IPRESOLVE_WHATEVER", 0 },
	{ "IPRESOLVE_V4", 1 },
	{ "IPRESOLVE_V6", 2 },
	{ "E_OK", E_OK },
	{ "E_UNSUPPORTED_PROTOCOL", E_UNSUPPORTED_PROTOCOL },
	{ "E_URL_MALFORMAT", E_URL_MALFORMAT },
	{ "E_COULDNT_RESOLVE_HOST", E_COULDNT_RESOLVE_HOST },
	{ "E_COULDNT_CONNECT", E_COULDNT_CONNECT },
	{ "E_WRITE_ERROR", E_WRITE_ERROR },
	{ "E_ABORTED_BY_CALLBACK", E_ABORTED_BY_CALLBACK },
	{ NULL, 0 },
};

static const struct {
	const char* name;
	int info;
} infoNames[] = {
	{ "effective_url", INFO_EFFECTIVE_URL },
	{ "response_code", INFO_RESPONSE_CODE },
	{ "size_download", INFO_SIZE_DOWNLOAD },
	{ "content_type", INFO_CONTENT_TYPE },
	{ "redirect_url", INFO_REDIRECT_URL },
	{ NULL, 0 },
};

static void createMetatables(lua_State* L)
{
	if (luaL_newmetatable(L, EASY_META)) {
		static const luaL_Reg methods[] = {
			{ "setopt", l_easySetopt },
			{ "setopt_writefunction", l_easySetoptWritefunction },
			{ "setopt_headerfunction", l_easySetoptHeaderfunction },
			{ "perform", l_easyPerform },
			{ "getinfo", l_easyGetinfo },
			{ "escape", l_easyEscape },
			{ "unescape", l_easyUnescape },
			{ "reset", l_easyReset },
			{ "close", l_easyClose },
			{ NULL, NULL },
		};
		lua_newtable(L);
		luaL_setfuncs(L, methods, 0);
		for (int i = 0; optNames[i].name; i++) {
			lua_pushinteger(L, optNames[i].opt);
			lua_pushcclosure(L, l_easySetoptNamed, 1);
			lua_pushfstring(L, "setopt_%s", optNames[i].name);
			lua_insert(L, -2);
			lua_settable(L, -3);
		}
		for (int i = 0; infoNames[i].name; i++) {
			lua_pushinteger(L, infoNames[i].info);
			lua_pushcclosure(L, l_easyGetinfoNamed, 1);
			lua_pushfstring(L, "getinfo_%s", infoNames[i].name);
			lua_insert(L, -2);
			lua_settable(L, -3);
		}
		lua_setfield(L, -2, "__index");
		lua_pushcfunction(L, l_easyClose);
		lua_setfield(L, -2, "__gc");
		lua_pushcfunction(L, l_easyToString);
		lua_setfield(L, -2, "__tostring");
	}
	lua_pop(L, 1);
	if (luaL_newmetatable(L, ERROR_META)) {
		static const luaL_Reg methods[] = {
			{ "msg", l_errorMsg },
			{ "no", l_errorNo },
			{ "name", l_errorName },
			{ "category", l_errorCategory },
			{ NULL, NULL },
		};
		lua_newtable(L);
		luaL_setfuncs(L, methods, 0);
		lua_setfield(L, -2, "__index");
		lua_pushcfunction(L, l_errorToString);
		lua_setfield(L, -2, "__tostring");
	}
	lua_pop(L, 1);
}

static int l_version(lua_State* L)
{
	lua_pushliteral(L, "libcurl/browser-fetch");
	return 1;
}

static int openModule(lua_State* L, bool safe)
{
	createMetatables(L);
	lua_newtable(L);
	lua_pushcfunction(L, safe ? l_easySafe : l_easyUnsafe);
	lua_setfield(L, -2, "easy");
	lua_pushcfunction(L, l_version);
	lua_setfield(L, -2, "version");
	for (int i = 0; constants[i].name; i++) {
		lua_pushinteger(L, constants[i].value);
		lua_setfield(L, -2, constants[i].name);
	}
	return 1;
}

int luaopen_lcurl_safe(lua_State* L)
{
	return openModule(L, true);
}

int luaopen_lcurl(lua_State* L)
{
	return openModule(L, false);
}
