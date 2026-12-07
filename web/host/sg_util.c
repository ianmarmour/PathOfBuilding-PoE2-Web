/*
** Utilities shared by the host (common/common.cpp).
*/
#include "sg.h"

#include <stdlib.h>
#include <string.h>
#include <ctype.h>

const float sg_colorEscape[10][4] = {
	{ 0.0f, 0.0f, 0.0f, 1.0f },  /* ^0 black */
	{ 1.0f, 0.0f, 0.0f, 1.0f },  /* ^1 red */
	{ 0.0f, 1.0f, 0.0f, 1.0f },  /* ^2 green */
	{ 0.0f, 0.0f, 1.0f, 1.0f },  /* ^3 blue */
	{ 1.0f, 1.0f, 0.0f, 1.0f },  /* ^4 yellow */
	{ 1.0f, 0.0f, 1.0f, 1.0f },  /* ^5 purple */
	{ 0.0f, 1.0f, 1.0f, 1.0f },  /* ^6 aqua */
	{ 1.0f, 1.0f, 1.0f, 1.0f },  /* ^7 white */
	{ 0.7f, 0.7f, 0.7f, 1.0f },  /* ^8 gray */
	{ 0.4f, 0.4f, 0.4f, 1.0f },  /* ^9 dark gray */
};

int sg_IsColorEscape(const char* str)
{
	if (str[0] != '^') {
		return 0;
	}
	if (isdigit((unsigned char)str[1])) {
		return 2;
	}
	else if (str[1] == 'x' || str[1] == 'X') {
		for (int c = 0; c < 6; c++) {
			if (!isxdigit((unsigned char)str[c + 2])) {
				return 0;
			}
		}
		return 8;
	}
	return 0;
}

int sg_IsColorEscapeU32(const uint32_t* str, size_t len)
{
	if (len < 2 || str[0] != '^') {
		return 0;
	}
	uint32_t d = str[1];
	if (d >= '0' && d <= '9') {
		return 2;
	}
	if (len >= 8 && (d == 'x' || d == 'X')) {
		for (int c = 0; c < 6; c++) {
			uint32_t ch = str[c + 2];
			if (!((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F') || (ch >= 'a' && ch <= 'f'))) {
				return 0;
			}
		}
		return 8;
	}
	return 0;
}

static int hexCharToInt(char c)
{
	if (c >= 'a') return c - 'a' + 10;
	if (c >= 'A') return c - 'A' + 10;
	return c - '0';
}

void sg_ReadColorEscape(const char* str, int len, float* out)
{
	switch (len) {
	case 2:
		memcpy(out, sg_colorEscape[str[1] - '0'], sizeof(float) * 3);
		break;
	case 8: {
		int xr = (hexCharToInt(str[2]) << 4) | hexCharToInt(str[3]);
		int xg = (hexCharToInt(str[4]) << 4) | hexCharToInt(str[5]);
		int xb = (hexCharToInt(str[6]) << 4) | hexCharToInt(str[7]);
		out[0] = xr / 255.0f;
		out[1] = xg / 255.0f;
		out[2] = xb / 255.0f;
		break;
	}
	}
}

size_t sg_DecodeUTF8(const char* input, size_t byteCount, uint32_t* out, uint32_t* offsets)
{
	const uint8_t* bytes = (const uint8_t*)input;
	size_t n = 0;
	for (size_t byteIdx = 0; byteIdx < byteCount;) {
		const uint8_t* b = bytes + byteIdx;
		size_t left = byteCount - byteIdx;
		if (offsets) offsets[n] = (uint32_t)byteIdx;
		uint32_t cp;
		if (*b >> 7 == 0) {
			cp = *b;
			byteIdx += 1;
		}
		else if (left >= 2 && b[0] >> 5 == 0x6 && b[1] >> 6 == 0x2) {
			cp = ((uint32_t)(b[0] & 0x1F) << 6) | (b[1] & 0x3F);
			byteIdx += 2;
		}
		else if (left >= 3 && b[0] >> 4 == 0xE && b[1] >> 6 == 0x2 && b[2] >> 6 == 0x2) {
			cp = ((uint32_t)(b[0] & 0xF) << 12) | ((uint32_t)(b[1] & 0x3F) << 6) | (b[2] & 0x3F);
			byteIdx += 3;
		}
		else if (left >= 4 && b[0] >> 3 == 0x1E && b[1] >> 6 == 0x2 && b[2] >> 6 == 0x2 && b[3] >> 6 == 0x2) {
			cp = ((uint32_t)(b[0] & 0x7) << 18) | ((uint32_t)(b[1] & 0x3F) << 12) | ((uint32_t)(b[2] & 0x3F) << 6) | (b[3] & 0x3F);
			byteIdx += 4;
		}
		else {
			cp = 0xFFFD;
			byteIdx += 1;
		}
		out[n++] = cp;
	}
	return n;
}

char* sg_strdup(const char* s)
{
	if (!s) return NULL;
	size_t n = strlen(s) + 1;
	char* d = malloc(n);
	memcpy(d, s, n);
	return d;
}

uint32_t sg_StringHash(const char* str, uint32_t mask)
{
	uint32_t h = 2166136261u;
	for (; *str; str++) {
		h ^= (uint8_t)tolower((unsigned char)*str);
		h *= 16777619u;
	}
	return h & mask;
}

char* sg_PathNormalize(const char* path)
{
	/* Converts backslashes, collapses "." and ".." components */
	size_t len = strlen(path);
	char* buf = malloc(len + 2);
	char* tmp = sg_strdup(path);
	for (char* p = tmp; *p; p++) {
		if (*p == '\\') *p = '/';
	}
	int absolute = tmp[0] == '/';
	char** parts = malloc(sizeof(char*) * (len / 2 + 2));
	int n = 0;
	for (char* tok = strtok(tmp, "/"); tok; tok = strtok(NULL, "/")) {
		if (strcmp(tok, ".") == 0) {
			continue;
		}
		if (strcmp(tok, "..") == 0) {
			if (n > 0 && strcmp(parts[n - 1], "..") != 0) {
				n--;
				continue;
			}
			if (absolute) {
				continue;
			}
		}
		parts[n++] = tok;
	}
	char* o = buf;
	if (absolute) *o++ = '/';
	for (int i = 0; i < n; i++) {
		size_t l = strlen(parts[i]);
		memcpy(o, parts[i], l);
		o += l;
		if (i + 1 < n) *o++ = '/';
	}
	if (o == buf) *o++ = '.';
	*o = 0;
	free(parts);
	free(tmp);
	return buf;
}

char* sg_PathJoin(const char* dir, const char* path)
{
	if (path[0] == '/' || path[0] == '\\' || !dir || !dir[0]) {
		return sg_PathNormalize(path);
	}
	size_t ld = strlen(dir), lp = strlen(path);
	char* j = malloc(ld + lp + 2);
	memcpy(j, dir, ld);
	j[ld] = '/';
	memcpy(j + ld + 1, path, lp + 1);
	char* n = sg_PathNormalize(j);
	free(j);
	return n;
}
