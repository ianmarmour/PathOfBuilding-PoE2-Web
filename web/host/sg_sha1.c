/*
 * Native implementation of the runtime's pure Lua 'sha1' module
 * (runtime/lua/sha1, v0.6.0), with the same interface:
 *   sha1.sha1(str) / sha1(str)   lowercase hex digest
 *   sha1.binary(str)             raw 20-byte digest
 *   sha1.hmac(key, text)         hex HMAC-SHA1
 *   sha1.hmac_binary(key, text)  raw HMAC-SHA1
 * It is preloaded so it takes the place of the Lua version: UpdateCheck.lua
 * hashes every installed file, which in interpreted Lua takes far too long
 * to fit within frames.
 */

#include <stdint.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"

typedef struct {
	uint32_t h[5];
	uint64_t len;
	unsigned char buf[64];
	size_t fill;
} sha1_ctx;

#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static void sha1_block(sha1_ctx *c, const unsigned char *p)
{
	uint32_t w[80];
	for (int i = 0; i < 16; i++) {
		w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) | ((uint32_t)p[i * 4 + 2] << 8) | p[i * 4 + 3];
	}
	for (int i = 16; i < 80; i++) {
		w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	}
	uint32_t a = c->h[0], b = c->h[1], d = c->h[3], e = c->h[4], cc = c->h[2];
	for (int i = 0; i < 80; i++) {
		uint32_t f, k;
		if (i < 20) {
			f = (b & cc) | (~b & d);
			k = 0x5A827999;
		} else if (i < 40) {
			f = b ^ cc ^ d;
			k = 0x6ED9EBA1;
		} else if (i < 60) {
			f = (b & cc) | (b & d) | (cc & d);
			k = 0x8F1BBCDC;
		} else {
			f = b ^ cc ^ d;
			k = 0xCA62C1D6;
		}
		uint32_t t = ROL(a, 5) + f + e + k + w[i];
		e = d;
		d = cc;
		cc = ROL(b, 30);
		b = a;
		a = t;
	}
	c->h[0] += a;
	c->h[1] += b;
	c->h[2] += cc;
	c->h[3] += d;
	c->h[4] += e;
}

static void sha1_init(sha1_ctx *c)
{
	c->h[0] = 0x67452301;
	c->h[1] = 0xEFCDAB89;
	c->h[2] = 0x98BADCFE;
	c->h[3] = 0x10325476;
	c->h[4] = 0xC3D2E1F0;
	c->len = 0;
	c->fill = 0;
}

static void sha1_update(sha1_ctx *c, const unsigned char *p, size_t n)
{
	c->len += n;
	if (c->fill) {
		size_t take = 64 - c->fill < n ? 64 - c->fill : n;
		memcpy(c->buf + c->fill, p, take);
		c->fill += take;
		p += take;
		n -= take;
		if (c->fill < 64) {
			return;
		}
		sha1_block(c, c->buf);
		c->fill = 0;
	}
	for (; n >= 64; p += 64, n -= 64) {
		sha1_block(c, p);
	}
	memcpy(c->buf, p, n);
	c->fill = n;
}

static void sha1_final(sha1_ctx *c, unsigned char out[20])
{
	uint64_t bits = c->len * 8;
	unsigned char pad[72] = { 0x80 };
	size_t padLen = (c->fill < 56 ? 56 : 120) - c->fill;
	for (int i = 0; i < 8; i++) {
		pad[padLen + i] = (unsigned char)(bits >> (56 - i * 8));
	}
	sha1_update(c, pad, padLen + 8);
	for (int i = 0; i < 5; i++) {
		out[i * 4] = c->h[i] >> 24;
		out[i * 4 + 1] = c->h[i] >> 16;
		out[i * 4 + 2] = c->h[i] >> 8;
		out[i * 4 + 3] = c->h[i];
	}
}

static void digest(const char *s, size_t n, unsigned char out[20])
{
	sha1_ctx c;
	sha1_init(&c);
	sha1_update(&c, (const unsigned char *)s, n);
	sha1_final(&c, out);
}

static void hmac(lua_State *L, unsigned char out[20])
{
	size_t keyLen, textLen;
	const char *key = luaL_checklstring(L, 1, &keyLen);
	const char *text = luaL_checklstring(L, 2, &textLen);
	unsigned char k[64] = { 0 }, ipad[64], opad[64], inner[20];
	if (keyLen > 64) {
		digest(key, keyLen, k);
	} else {
		memcpy(k, key, keyLen);
	}
	for (int i = 0; i < 64; i++) {
		ipad[i] = k[i] ^ 0x36;
		opad[i] = k[i] ^ 0x5c;
	}
	sha1_ctx c;
	sha1_init(&c);
	sha1_update(&c, ipad, 64);
	sha1_update(&c, (const unsigned char *)text, textLen);
	sha1_final(&c, inner);
	sha1_init(&c);
	sha1_update(&c, opad, 64);
	sha1_update(&c, inner, 20);
	sha1_final(&c, out);
}

static int pushHex(lua_State *L, const unsigned char d[20])
{
	static const char hex[] = "0123456789abcdef";
	char s[40];
	for (int i = 0; i < 20; i++) {
		s[i * 2] = hex[d[i] >> 4];
		s[i * 2 + 1] = hex[d[i] & 15];
	}
	lua_pushlstring(L, s, 40);
	return 1;
}

static int l_sha1(lua_State *L)
{
	size_t n;
	const char *s = luaL_checklstring(L, 1, &n);
	unsigned char d[20];
	digest(s, n, d);
	return pushHex(L, d);
}

static int l_binary(lua_State *L)
{
	size_t n;
	const char *s = luaL_checklstring(L, 1, &n);
	unsigned char d[20];
	digest(s, n, d);
	lua_pushlstring(L, (const char *)d, 20);
	return 1;
}

static int l_hmac(lua_State *L)
{
	unsigned char d[20];
	hmac(L, d);
	return pushHex(L, d);
}

static int l_hmacBinary(lua_State *L)
{
	unsigned char d[20];
	hmac(L, d);
	lua_pushlstring(L, (const char *)d, 20);
	return 1;
}

static int l_call(lua_State *L)
{
	lua_remove(L, 1);
	return l_sha1(L);
}

int luaopen_sha1(lua_State *L)
{
	static const luaL_Reg funcs[] = {
		{ "sha1", l_sha1 },
		{ "binary", l_binary },
		{ "hmac", l_hmac },
		{ "hmac_binary", l_hmacBinary },
		{ NULL, NULL }
	};
	luaL_newlib(L, funcs);
	lua_pushliteral(L, "0.6.0");
	lua_setfield(L, -2, "version");
	lua_newtable(L);
	lua_pushcfunction(L, l_call);
	lua_setfield(L, -2, "__call");
	lua_setmetatable(L, -2);
	return 1;
}
