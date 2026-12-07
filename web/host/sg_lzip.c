/*
 * The 'lzip' module the native runtime ships (zip archive reader used by
 * UpdateCheck.lua):
 *   zip = lzip.open(path)          -- nil if it isn't a readable zip
 *   file = zip:OpenFile(name)      -- nil if missing or not extractable
 *   data = file:Read("*a" | n)
 *   file:Close()  zip:Close()
 * Stored and deflated entries are supported.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"
#include "zlib.h"

#define ZIP_MT "lzip.zip"
#define FILE_MT "lzip.file"

typedef struct {
	unsigned char *data;	/* the whole archive */
	size_t size;
	size_t cdOffset;	/* central directory */
	unsigned cdCount;
} zip_t;

typedef struct {
	unsigned char *data;	/* the extracted file */
	size_t size;
	size_t pos;
} zfile_t;

static unsigned rd16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static unsigned rd32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24); }

static int l_open(lua_State *L)
{
	const char *path = luaL_checkstring(L, 1);
	FILE *f = fopen(path, "rb");
	if (!f) {
		return 0;
	}
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	unsigned char *data = size > 0 ? malloc(size) : NULL;
	if (!data || fread(data, 1, size, f) != (size_t)size) {
		free(data);
		fclose(f);
		return 0;
	}
	fclose(f);
	/* Find the end of central directory record (it may be followed by a comment) */
	long eocd = -1;
	for (long i = size - 22; i >= 0 && i >= size - 22 - 65535; i--) {
		if (rd32(data + i) == 0x06054b50) {
			eocd = i;
			break;
		}
	}
	if (eocd < 0) {
		free(data);
		return 0;
	}
	size_t cdOffset = rd32(data + eocd + 16);
	if (cdOffset >= (size_t)size) {
		free(data);
		return 0;
	}
	zip_t *zip = lua_newuserdatauv(L, sizeof(zip_t), 0);
	zip->data = data;
	zip->size = size;
	zip->cdOffset = cdOffset;
	zip->cdCount = rd16(data + eocd + 10);
	luaL_setmetatable(L, ZIP_MT);
	return 1;
}

static zip_t *checkZip(lua_State *L)
{
	zip_t *zip = luaL_checkudata(L, 1, ZIP_MT);
	luaL_argcheck(L, zip->data != NULL, 1, "zip is closed");
	return zip;
}

static int l_zipOpenFile(lua_State *L)
{
	zip_t *zip = checkZip(L);
	size_t nameLen;
	const char *name = luaL_checklstring(L, 2, &nameLen);
	size_t p = zip->cdOffset;
	for (unsigned i = 0; i < zip->cdCount; i++) {
		if (p + 46 > zip->size || rd32(zip->data + p) != 0x02014b50) {
			return 0;
		}
		const unsigned char *e = zip->data + p;
		unsigned method = rd16(e + 10);
		size_t compSize = rd32(e + 20);
		size_t size = rd32(e + 24);
		unsigned fnLen = rd16(e + 28), extraLen = rd16(e + 30), commentLen = rd16(e + 32);
		size_t local = rd32(e + 42);
		if (p + 46 + fnLen > zip->size) {
			return 0;
		}
		if (fnLen == nameLen && !memcmp(e + 46, name, nameLen)) {
			if (local + 30 > zip->size || rd32(zip->data + local) != 0x04034b50) {
				return 0;
			}
			size_t start = local + 30 + rd16(zip->data + local + 26) + rd16(zip->data + local + 28);
			if (start > zip->size || compSize > zip->size - start) {
				return 0;
			}
			unsigned char *out = malloc(size ? size : 1);
			if (!out) {
				return 0;
			}
			if (method == 0 && compSize == size) {
				memcpy(out, zip->data + start, size);
			} else if (method == 8) {
				z_stream zs;
				memset(&zs, 0, sizeof(zs));
				if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
					free(out);
					return 0;
				}
				zs.next_in = zip->data + start;
				zs.avail_in = (uInt)compSize;
				zs.next_out = out;
				zs.avail_out = (uInt)size;
				int ret = inflate(&zs, Z_FINISH);
				inflateEnd(&zs);
				if (ret != Z_STREAM_END || zs.total_out != size) {
					free(out);
					return 0;
				}
			} else {
				free(out);
				return 0;
			}
			zfile_t *file = lua_newuserdatauv(L, sizeof(zfile_t), 0);
			file->data = out;
			file->size = size;
			file->pos = 0;
			luaL_setmetatable(L, FILE_MT);
			return 1;
		}
		p += 46 + fnLen + extraLen + commentLen;
	}
	return 0;
}

static int l_zipClose(lua_State *L)
{
	zip_t *zip = luaL_checkudata(L, 1, ZIP_MT);
	free(zip->data);
	zip->data = NULL;
	return 0;
}

static int l_fileRead(lua_State *L)
{
	zfile_t *file = luaL_checkudata(L, 1, FILE_MT);
	luaL_argcheck(L, file->data != NULL, 1, "file is closed");
	size_t left = file->size - file->pos;
	size_t n = left;
	if (lua_type(L, 2) == LUA_TNUMBER) {
		lua_Number want = lua_tonumber(L, 2);
		n = want < 0 ? 0 : (want < (lua_Number)left ? (size_t)want : left);
		if (left == 0 && want > 0) {
			return 0;
		}
	}
	lua_pushlstring(L, (const char *)file->data + file->pos, n);
	file->pos += n;
	return 1;
}

static int l_fileClose(lua_State *L)
{
	zfile_t *file = luaL_checkudata(L, 1, FILE_MT);
	free(file->data);
	file->data = NULL;
	return 0;
}

static void newMeta(lua_State *L, const char *name, const luaL_Reg *methods, lua_CFunction gc)
{
	luaL_newmetatable(L, name);
	lua_newtable(L);
	luaL_setfuncs(L, methods, 0);
	lua_setfield(L, -2, "__index");
	lua_pushcfunction(L, gc);
	lua_setfield(L, -2, "__gc");
	lua_pop(L, 1);
}

int luaopen_lzip(lua_State *L)
{
	static const luaL_Reg zipMethods[] = {
		{ "OpenFile", l_zipOpenFile },
		{ "Close", l_zipClose },
		{ NULL, NULL }
	};
	static const luaL_Reg fileMethods[] = {
		{ "Read", l_fileRead },
		{ "Close", l_fileClose },
		{ NULL, NULL }
	};
	newMeta(L, ZIP_MT, zipMethods, l_zipClose);
	newMeta(L, FILE_MT, fileMethods, l_fileClose);
	lua_newtable(L);
	lua_pushcfunction(L, l_open);
	lua_setfield(L, -2, "open");
	return 1;
}
