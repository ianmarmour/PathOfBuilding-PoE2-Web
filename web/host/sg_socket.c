/*
** LuaSocket's socket.core for the browser: the TCP server that Path of
** Building's LaunchServer.lua runs to receive the redirect at the end of a
** pathofexile.com login (OAuth), on http://localhost:<port>.
**
** A web page cannot listen on a port. Instead, a server that listens and
** waits in accept() asks the page (js_socket_listen) for the address the
** browser was redirected to: the login ends on that localhost address,
** which does not load, and the user pastes it into the page. accept() then
** returns a connection whose request line is "GET <path> HTTP/1.1" for that
** address, as the real server would receive it; what the script sends back
** is discarded.
**
** Only servers are provided (tcp4/tcp6/tcp: bind, listen, accept,
** getsockname, settimeout, setoption, close), plus socket.gettime/sleep
** and the newtry/protect helpers that runtime/lua/socket.lua needs to load.
** Outgoing connections fail with "not supported".
*/
#include "sg.h"
#include "lauxlib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SERVER_META "tcp{server}"
#define CLIENT_META "tcp{client}"

/* How long accept() waits for the user, whatever timeout the script set */
#define ACCEPT_MAX_WAIT 600.0

typedef struct {
	int port;
	bool bound;
	bool listening;
	bool closed;
	double timeout;  /* seconds, < 0: none */
	double waitStart;  /* when the current accept() began */
	double waitUntil;  /* the user cancelled: accept() waits until then */
} server_t;

typedef struct {
	char* request;  /* request line still to be received */
	bool closed;
} client_t;

#define MAX_SERVERS 8
static server_t* servers[MAX_SERVERS];

static bool portInUse(int port)
{
	for (int i = 0; i < MAX_SERVERS; i++) {
		if (servers[i] && servers[i]->bound && !servers[i]->closed && servers[i]->port == port) {
			return true;
		}
	}
	return false;
}

static void forget(server_t* s)
{
	for (int i = 0; i < MAX_SERVERS; i++) {
		if (servers[i] == s) {
			servers[i] = NULL;
		}
	}
}

static int newServer(lua_State* L)
{
	server_t* s = lua_newuserdatauv(L, sizeof(server_t), 0);
	memset(s, 0, sizeof(*s));
	s->timeout = -1;
	luaL_setmetatable(L, SERVER_META);
	return 1;
}

static server_t* checkServer(lua_State* L)
{
	return luaL_checkudata(L, 1, SERVER_META);
}

static int l_serverBind(lua_State* L)
{
	server_t* s = checkServer(L);
	const char* host = luaL_checkstring(L, 2);
	int port = (int)luaL_checkinteger(L, 3);
	if (s->closed || s->bound) {
		lua_pushnil(L);
		lua_pushstring(L, "closed");
		return 2;
	}
	if (strcmp(host, "localhost") && strcmp(host, "127.0.0.1") && strcmp(host, "*") && strcmp(host, "0.0.0.0")) {
		lua_pushnil(L);
		lua_pushstring(L, "address not available");
		return 2;
	}
	if (port == 0) {
		for (port = 49152; portInUse(port); port++) {}
	}
	if (portInUse(port)) {
		lua_pushnil(L);
		lua_pushstring(L, "address already in use");
		return 2;
	}
	int slot = -1;
	for (int i = 0; i < MAX_SERVERS; i++) {
		if (!servers[i]) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		lua_pushnil(L);
		lua_pushstring(L, "too many open sockets");
		return 2;
	}
	servers[slot] = s;
	s->port = port;
	s->bound = true;
	lua_pushinteger(L, 1);
	return 1;
}

static int l_serverListen(lua_State* L)
{
	server_t* s = checkServer(L);
	if (!s->bound || s->closed) {
		lua_pushnil(L);
		lua_pushstring(L, "closed");
		return 2;
	}
	s->listening = true;
	lua_pushinteger(L, 1);
	return 1;
}

static int l_serverGetsockname(lua_State* L)
{
	server_t* s = checkServer(L);
	if (!s->bound) {
		lua_pushnil(L);
		lua_pushstring(L, "not bound");
		return 2;
	}
	lua_pushstring(L, "127.0.0.1");
	lua_pushinteger(L, s->port);
	lua_pushstring(L, "inet");
	return 3;
}

static int l_settimeout(lua_State* L)
{
	server_t* s = lua_touserdata(L, 1);
	if (luaL_testudata(L, 1, SERVER_META)) {
		s->timeout = lua_isnoneornil(L, 2) ? -1 : luaL_checknumber(L, 2);
	}
	lua_pushinteger(L, 1);
	return 1;
}

static int l_setoption(lua_State* L)
{
	lua_pushinteger(L, 1);
	return 1;
}

static void stopWaiting(server_t* s)
{
	if (s->waitStart > 0) {
		js_socket_listen(s->port, 0);
		s->waitStart = 0;
	}
}

static int l_serverClose(lua_State* L)
{
	server_t* s = checkServer(L);
	stopWaiting(s);
	s->closed = true;
	forget(s);
	lua_pushinteger(L, 1);
	return 1;
}

static int pushClient(lua_State* L, char* url)
{
	/* "http://localhost:49082/?code=..." -> "GET /?code=... HTTP/1.1" */
	const char* path = url;
	const char* scheme = strstr(url, "://");
	if (scheme) {
		path = strchr(scheme + 3, '/');
		if (!path) {
			path = "/";
		}
	}
	client_t* c = lua_newuserdatauv(L, sizeof(client_t), 0);
	memset(c, 0, sizeof(*c));
	luaL_setmetatable(L, CLIENT_META);
	size_t len = strlen(path) + 16;
	c->request = malloc(len);
	snprintf(c->request, len, "GET %s HTTP/1.1", path);
	free(url);
	return 1;
}

static int acceptK(lua_State* L, int status, lua_KContext ctx)
{
	(void)status;
	(void)ctx;
	server_t* s = checkServer(L);
	double now = js_now();
	if (s->closed) {
		lua_pushnil(L);
		lua_pushstring(L, "closed");
		return 2;
	}
	if (s->waitUntil > 0) {
		/* The user cancelled: time out as the script asked */
		if (now >= s->waitUntil) {
			lua_pushnil(L);
			lua_pushstring(L, "timeout");
			return 2;
		}
		return ss_YieldIO(L, 0, acceptK);
	}
	int state = 0;
	char* url = js_socket_poll(s->port, &state);
	if (url) {
		stopWaiting(s);
		return pushClient(L, url);
	}
	if (state < 0 || now - s->waitStart >= ACCEPT_MAX_WAIT * 1000.0) {
		/* Cancelled, or nobody came: further accepts wait out their timeout */
		stopWaiting(s);
		double t = s->timeout < 0 ? 0 : s->timeout;
		s->waitUntil = now + t * 1000.0;
		lua_pushnil(L);
		lua_pushstring(L, "timeout");
		return 2;
	}
	return ss_YieldIO(L, 0, acceptK);
}

static int l_serverAccept(lua_State* L)
{
	server_t* s = checkServer(L);
	lua_settop(L, 1);
	if (!s->listening || s->closed) {
		lua_pushnil(L);
		lua_pushstring(L, "closed");
		return 2;
	}
	if (s->waitUntil > 0) {
		/* Cancelled earlier: honour this call's timeout */
		double t = s->timeout < 0 ? 0 : s->timeout;
		s->waitUntil = js_now() + t * 1000.0;
	}
	else if (s->waitStart == 0) {
		s->waitStart = js_now();
		js_socket_listen(s->port, 1);
	}
	if (!ss_CanYield(L)) {
		/* Not in a sub script: nothing can arrive while this call blocks */
		lua_pushnil(L);
		lua_pushstring(L, "timeout");
		return 2;
	}
	return acceptK(L, 0, 0);
}

static int l_serverGc(lua_State* L)
{
	server_t* s = checkServer(L);
	stopWaiting(s);
	forget(s);
	return 0;
}

static int l_serverTostring(lua_State* L)
{
	lua_pushfstring(L, "tcp{server}: %p", lua_touserdata(L, 1));
	return 1;
}

static client_t* checkClient(lua_State* L)
{
	return luaL_checkudata(L, 1, CLIENT_META);
}

static int l_clientReceive(lua_State* L)
{
	client_t* c = checkClient(L);
	if (c->closed || !c->request) {
		lua_pushnil(L);
		lua_pushstring(L, "closed");
		return 2;
	}
	/* One line (the request line); then the headers end */
	lua_pushstring(L, c->request);
	free(c->request);
	c->request = strdup("");
	return 1;
}

static int l_clientSend(lua_State* L)
{
	client_t* c = checkClient(L);
	size_t len;
	luaL_checklstring(L, 2, &len);
	if (c->closed) {
		lua_pushnil(L);
		lua_pushstring(L, "closed");
		return 2;
	}
	lua_pushinteger(L, (lua_Integer)len);
	return 1;
}

static int l_clientClose(lua_State* L)
{
	client_t* c = checkClient(L);
	c->closed = true;
	free(c->request);
	c->request = NULL;
	lua_pushinteger(L, 1);
	return 1;
}

static int l_clientGc(lua_State* L)
{
	client_t* c = checkClient(L);
	free(c->request);
	c->request = NULL;
	return 0;
}

static int l_notSupported(lua_State* L)
{
	lua_pushnil(L);
	lua_pushstring(L, "not supported in the browser");
	return 2;
}

static int l_gettime(lua_State* L)
{
	lua_pushnumber(L, js_now() / 1000.0);
	return 1;
}

static int l_sleep(lua_State* L)
{
	/* Cannot block the thread */
	return 0;
}

/* newtry and protect (except.c), in Lua */
static const char helpers[] =
	"local socket = ...\n"
	"function socket.newtry(finalizer)\n"
	"  return function(...)\n"
	"    if not (...) then\n"
	"      if finalizer then pcall(finalizer) end\n"
	"      error({ (select(2, ...)) }, 0)\n"
	"    end\n"
	"    return ...\n"
	"  end\n"
	"end\n"
	"function socket.protect(f)\n"
	"  return function(...)\n"
	"    local r = table.pack(pcall(f, ...))\n"
	"    if r[1] then return table.unpack(r, 2, r.n) end\n"
	"    if type(r[2]) == 'table' then return nil, r[2][1] end\n"
	"    error(r[2], 0)\n"
	"  end\n"
	"end\n";

int luaopen_socket_core(lua_State* L)
{
	static const luaL_Reg serverMethods[] = {
		{ "bind", l_serverBind },
		{ "listen", l_serverListen },
		{ "accept", l_serverAccept },
		{ "getsockname", l_serverGetsockname },
		{ "settimeout", l_settimeout },
		{ "setoption", l_setoption },
		{ "close", l_serverClose },
		{ "connect", l_notSupported },
		{ NULL, NULL }
	};
	static const luaL_Reg clientMethods[] = {
		{ "receive", l_clientReceive },
		{ "send", l_clientSend },
		{ "settimeout", l_settimeout },
		{ "setoption", l_setoption },
		{ "close", l_clientClose },
		{ NULL, NULL }
	};
	luaL_newmetatable(L, SERVER_META);
	luaL_newlib(L, serverMethods);
	lua_setfield(L, -2, "__index");
	lua_pushcfunction(L, l_serverGc);
	lua_setfield(L, -2, "__gc");
	lua_pushcfunction(L, l_serverTostring);
	lua_setfield(L, -2, "__tostring");
	lua_pop(L, 1);
	luaL_newmetatable(L, CLIENT_META);
	luaL_newlib(L, clientMethods);
	lua_setfield(L, -2, "__index");
	lua_pushcfunction(L, l_clientGc);
	lua_setfield(L, -2, "__gc");
	lua_pop(L, 1);

	static const luaL_Reg funcs[] = {
		{ "tcp", newServer },
		{ "tcp4", newServer },
		{ "tcp6", newServer },
		{ "connect", l_notSupported },
		{ "gettime", l_gettime },
		{ "sleep", l_sleep },
		{ NULL, NULL }
	};
	luaL_newlib(L, funcs);
	lua_pushliteral(L, "LuaSocket 3.0.0");
	lua_setfield(L, -2, "_VERSION");
	lua_newtable(L);  /* dns */
	lua_pushcfunction(L, l_notSupported);
	lua_setfield(L, -2, "getaddrinfo");
	lua_setfield(L, -2, "dns");
	if (luaL_loadbuffer(L, helpers, sizeof(helpers) - 1, "=socket.core") == LUA_OK) {
		lua_pushvalue(L, -2);
		lua_call(L, 1, 0);
	}
	else {
		lua_pop(L, 1);
	}
	return 1;
}
