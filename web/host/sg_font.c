/*
** Bitmap fonts (r_font.cpp). Fonts are the .tgf/.tga pairs in
** runtime/SimpleGraphic/Fonts; metrics and layout follow SimpleGraphic
** exactly, since Path of Building's UI layout depends on them.
*/
#include "sg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

typedef struct {
	float tcLeft, tcRight, tcTop, tcBottom;
	int width, spLeft, spRight;
} glyph_t;

typedef struct {
	sg_tex_t* tex;
	int height;
	int numGlyph;
	glyph_t glyphs[128];
} fontHeight_t;

typedef struct {
	int numFontHeight;
	fontHeight_t* fontHeights[64];
	int maxHeight;
	int* fontHeightMap;
} font_t;

typedef struct {
	fontHeight_t* fh;
	int heightIdx;
} fontHeightEntry_t;

typedef struct {
	fontHeight_t* fh;
	int yPad;
} embeddedFontSpec_t;

static font_t fonts[F_NUMFONTS];
static const glyph_t defGlyph;

static const glyph_t* fhGlyph(const fontHeight_t* fh, char ch)
{
	if ((unsigned char)ch >= fh->numGlyph) {
		return &defGlyph;
	}
	return &fh->glyphs[(unsigned char)ch];
}

static void fontLoad(font_t* f, const char* fontName)
{
	memset(f, 0, sizeof(*f));
	char base[512], path[600];
	snprintf(base, sizeof(base), "%s/SimpleGraphic/Fonts/%s", ui.runtimePath, fontName);
	snprintf(path, sizeof(path), "%s.tgf", base);
	FILE* tgf = fopen(path, "r");
	if (!tgf) {
		con_Warning("font \"%s\" not found", fontName);
		return;
	}
	fontHeight_t* fh = NULL;
	char line[512];
	while (fgets(line, sizeof(line), tgf)) {
		unsigned h, x, y, w;
		int sl, sr;
		if (sscanf(line, "HEIGHT %u;", &h) == 1) {
			if (f->numFontHeight >= 64) break;
			fh = calloc(1, sizeof(fontHeight_t));
			f->fontHeights[f->numFontHeight++] = fh;
			snprintf(path, sizeof(path), "%s.%u.tga", base, h);
			fh->tex = tex_Create(path, TF_NOMIPMAP);
			fh->height = (int)h;
			if ((int)h > f->maxHeight) {
				f->maxHeight = (int)h;
			}
			fh->numGlyph = 0;
		}
		else if (fh && sscanf(line, "GLYPH %u %u %u %d %d;", &x, &y, &w, &sl, &sr) == 5) {
			if (fh->numGlyph >= 128) continue;
			glyph_t* g = &fh->glyphs[fh->numGlyph++];
			g->tcLeft = (float)x / fh->tex->fileWidth;
			g->tcRight = (float)(x + w) / fh->tex->fileWidth;
			g->tcTop = (float)y / fh->tex->fileHeight;
			g->tcBottom = (float)(y + fh->height) / fh->tex->fileHeight;
			g->width = (int)w;
			g->spLeft = sl;
			g->spRight = sr;
		}
	}
	fclose(tgf);
	f->fontHeightMap = calloc(f->maxHeight + 1, sizeof(int));
	for (int i = 0; i < f->numFontHeight; i++) {
		int gh = f->fontHeights[i]->height;
		for (int h = gh; h <= f->maxHeight; h++) {
			f->fontHeightMap[h] = i;
		}
		if (i > 0) {
			int belowH = f->fontHeights[i - 1]->height;
			int lim = (gh - belowH - 1) / 2;
			for (int b = 0; b < lim; b++) {
				f->fontHeightMap[gh - b - 1] = i;
			}
		}
	}
}

void font_InitAll(void)
{
	fontLoad(&fonts[F_FIXED], "Bitstream Vera Sans Mono");
	fontLoad(&fonts[F_VAR], "Liberation Sans");
	fontLoad(&fonts[F_VAR_BOLD], "Liberation Sans Bold");
	fontLoad(&fonts[F_FONTIN_SC], "Fontin SmallCaps");
	fontLoad(&fonts[F_FONTIN_SC_ITALIC], "Fontin SmallCaps Italic");
	fontLoad(&fonts[F_FONTIN], "Fontin");
	fontLoad(&fonts[F_FONTIN_ITALIC], "Fontin Italic");
}

static size_t buildTofuString(uint32_t cp, uint32_t* out)
{
	char buf[32];
	int n = snprintf(buf, sizeof(buf), "[U+%04X]", (unsigned)cp);
	for (int i = 0; i < n; i++) {
		out[i] = (unsigned char)buf[i];
	}
	return (size_t)n;
}

enum { tofuSizeReduction = 3 };

static fontHeightEntry_t findFontHeight(font_t* f, int height)
{
	fontHeightEntry_t ret;
	if (height > f->maxHeight) {
		ret.heightIdx = f->numFontHeight - 1;
	}
	else if (height < 0) {
		ret.heightIdx = 0;
	}
	else {
		ret.heightIdx = f->fontHeightMap[height];
	}
	ret.fh = f->fontHeights[ret.heightIdx];
	return ret;
}

static embeddedFontSpec_t findSmallerFontHeight(font_t* f, int height, int heightIdx, int sizeReduction)
{
	embeddedFontSpec_t ret;
	ret.fh = f->fontHeights[heightIdx];
	ret.yPad = 0;
	for (int tofuIdx = heightIdx - 1; tofuIdx >= 0; --tofuIdx) {
		fontHeight_t* cand = f->fontHeights[tofuIdx];
		int heightDiff = height - cand->height;
		if (heightDiff >= sizeReduction) {
			ret.fh = cand;
			ret.yPad = (int)ceilf(heightDiff / 2.0f);
			break;
		}
	}
	return ret;
}

static int heightIndex(font_t* f, fontHeight_t* fh)
{
	for (int i = 0; i < f->numFontHeight; i++) {
		if (f->fontHeights[i] == fh) return i;
	}
	return f->numFontHeight;
}

static int measureCodepoint(const fontHeight_t* fh, uint32_t cp)
{
	const glyph_t* g = fhGlyph(fh, (char)(unsigned char)cp);
	return g->width + g->spLeft + g->spRight;
}

static int stringWidthInternal(font_t* f, fontHeight_t* fh, const uint32_t* str, size_t len, int height, float scale)
{
	embeddedFontSpec_t tofuFont = findSmallerFontHeight(f, height, heightIndex(f, fh), tofuSizeReduction);
	float width = 0.0f;
	uint32_t tofu[16];
	for (size_t idx = 0; idx < len;) {
		uint32_t ch = str[idx];
		int escLen = sg_IsColorEscapeU32(str + idx, len - idx);
		if (escLen) {
			idx += escLen;
		}
		else if (ch >= (unsigned)fh->numGlyph) {
			size_t n = buildTofuString(ch, tofu);
			for (size_t i = 0; i < n; i++) {
				width += measureCodepoint(tofuFont.fh, tofu[i]);
				width = ceilf(width);
			}
			++idx;
		}
		else if (ch == '\t') {
			const glyph_t* g = fhGlyph(fh, ' ');
			int spWidth = g->width + g->spLeft + g->spRight;
			width += spWidth * 4 * scale;
			width = ceilf(width);
			++idx;
		}
		else {
			width += measureCodepoint(fh, ch) * scale;
			width = ceilf(width);
			++idx;
		}
	}
	return (int)width;
}

int font_StringWidth(int font, int height, const uint32_t* str, size_t len)
{
	font_t* f = &fonts[font];
	if (!f->numFontHeight) return 0;
	fontHeight_t* fh = findFontHeight(f, height).fh;
	int max = 0;
	const float scale = (float)height / fh->height;
	size_t i = 0;
	while (i < len) {
		size_t lineEnd = i;
		while (lineEnd < len && str[lineEnd] != '\n') lineEnd++;
		if (lineEnd != i) {
			int lw = stringWidthInternal(f, fh, str + i, lineEnd - i, height, scale);
			if (lw > max) max = lw;
		}
		if (lineEnd == len) break;
		i = lineEnd + 1;
	}
	return max;
}

static size_t stringCursorInternal(font_t* f, fontHeight_t* fh, const uint32_t* str, size_t len, int height, float scale, int curX)
{
	embeddedFontSpec_t tofuFont = findSmallerFontHeight(f, height, heightIndex(f, fh), tofuSizeReduction);
	float x = 0.0f;
	size_t i = 0;
	size_t lineEnd = 0;
	while (lineEnd < len && str[lineEnd] != '\n') lineEnd++;
	uint32_t tofu[16];
	while (i != lineEnd) {
		int escLen = sg_IsColorEscapeU32(str + i, len - i);
		if (escLen) {
			i += escLen;
		}
		else if (str[i] >= (unsigned)fh->numGlyph) {
			size_t n = buildTofuString(str[i], tofu);
			for (size_t k = 0; k < n; k++) {
				x += measureCodepoint(tofuFont.fh, tofu[k]);
				x = ceilf(x);
				if (curX <= x) {
					return i;
				}
			}
			++i;
		}
		else if (str[i] == '\t') {
			const glyph_t* g = fhGlyph(fh, ' ');
			float fullWidth = (g->width + g->spLeft + g->spRight) * 4.0f * scale;
			float halfWidth = ceilf(fullWidth / 2.0f);
			x += halfWidth;
			x = ceilf(x);
			if (curX <= x) {
				break;
			}
			x += fullWidth - halfWidth;
			x = ceilf(x);
			if (curX <= x) {
				break;
			}
			++i;
		}
		else {
			x += measureCodepoint(fh, str[i]) * scale;
			x = ceilf(x);
			if (curX <= x) {
				break;
			}
			++i;
		}
	}
	return i;
}

size_t font_StringCursorIndex(int font, int height, const uint32_t* str, size_t len, int curX, int curY)
{
	font_t* f = &fonts[font];
	if (!f->numFontHeight) return 0;
	fontHeight_t* fh = findFontHeight(f, height).fh;
	int lastIndex = 0;
	int lineY = height;
	float scale = (float)height / fh->height;
	size_t i = 0;
	while (i != len) {
		size_t lineEnd = i;
		while (lineEnd < len && str[lineEnd] != '\n') lineEnd++;
		lastIndex = (int)stringCursorInternal(f, fh, str + i, lineEnd - i, height, scale, curX);
		if (curY <= lineY) {
			break;
		}
		if (lineEnd == len) {
			break;
		}
		i = lineEnd + 1;
		lineY += height;
	}
	return i + lastIndex;
}

static void drawTextLine(font_t* f, float posX, float posY, int align, int height, float* col, const uint32_t* str, size_t len)
{
	/* Check if the line is visible */
	if (posY >= r.winH || posY <= -height) {
		/* Just process the colour codes */
		size_t i = 0;
		while (i < len) {
			int escLen = sg_IsColorEscapeU32(str + i, len - i);
			if (escLen) {
				char esc[9];
				for (int k = 0; k < escLen; k++) esc[k] = (char)str[i + k];
				esc[escLen] = 0;
				sg_ReadColorEscape(esc, escLen, col);
				col[3] = 1.0f;
				r_LayerColor(col);
				i += escLen;
				continue;
			}
			i++;
		}
		return;
	}
	fontHeightEntry_t mainFont = findFontHeight(f, height);
	fontHeight_t* fh = mainFont.fh;
	float scale = (float)height / fh->height;
	embeddedFontSpec_t tofuFont = findSmallerFontHeight(f, height, mainFont.heightIdx, tofuSizeReduction);
	float x = posX;
	float y = floorf(posY);
	if (align != F_LEFT) {
		float width = (float)stringWidthInternal(f, fh, str, len, height, scale);
		switch (align) {
		case F_CENTRE:
			x = floorf((r_VirtualScreenWidth() - width) / 2.0f + posX);
			break;
		case F_RIGHT:
			x = floorf(r_VirtualScreenWidth() - width - posX);
			break;
		case F_CENTRE_X:
			x = floorf(posX - width / 2.0f);
			break;
		case F_RIGHT_X:
			x = floorf(posX - width);
			break;
		}
	}
	x = roundf(x);
	sg_tex_t* curTex = NULL;
	const float vsw = (float)r_VirtualScreenWidth();
#define DRAW_CODEPOINT(FH, HEIGHT, SCALE, YSHIFT, CP) do { \
		fontHeight_t* dfh = (FH); \
		float cpY = y + (YSHIFT); \
		if (curTex != dfh->tex) { \
			curTex = dfh->tex; \
			r_LayerBind(dfh->tex); \
		} \
		const glyph_t* g = fhGlyph(dfh, (char)(unsigned char)(CP)); \
		x += g->spLeft * (SCALE); \
		if (g->width) { \
			float w = g->width * (SCALE); \
			if (x + w >= 0 && x < vsw) { \
				r_LayerQuad(g->tcLeft, g->tcTop, x, cpY, \
					g->tcRight, g->tcTop, x + w, cpY, \
					g->tcRight, g->tcBottom, x + w, cpY + (HEIGHT), \
					g->tcLeft, g->tcBottom, x, cpY + (HEIGHT), 0); \
			} \
			x += w; \
		} \
		x += g->spRight * (SCALE); \
		x = ceilf(x); \
	} while (0)
	uint32_t tofu[16];
	for (size_t i = 0; i < len;) {
		uint32_t ch = str[i];
		if (ch >= (unsigned)fh->numGlyph) {
			size_t n = buildTofuString(ch, tofu);
			for (size_t k = 0; k < n; k++) {
				DRAW_CODEPOINT(tofuFont.fh, tofuFont.fh->height, 1.0f, tofuFont.yPad, tofu[k]);
			}
			i++;
			continue;
		}
		int escLen = sg_IsColorEscapeU32(str + i, len - i);
		if (escLen) {
			char esc[9];
			for (int k = 0; k < escLen; k++) esc[k] = (char)str[i + k];
			esc[escLen] = 0;
			sg_ReadColorEscape(esc, escLen, col);
			col[3] = 1.0f;
			r_LayerColor(col);
			i += escLen;
			continue;
		}
		if (ch == '\t') {
			const glyph_t* g = fhGlyph(fh, ' ');
			int spWidth = g->width + g->spLeft + g->spRight;
			x += (spWidth << 2) * scale;
			i++;
			continue;
		}
		DRAW_CODEPOINT(fh, height, scale, 0, ch);
		i++;
	}
#undef DRAW_CODEPOINT
}

void font_Draw(int font, float x, float y, int align, int height, float* col, const uint32_t* str, size_t len)
{
	font_t* f = &fonts[font];
	if (len == 0 || !f->numFontHeight) {
		return;
	}
	r_LayerColor(col);
	size_t i = 0;
	for (;;) {
		size_t lineEnd = i;
		while (lineEnd < len && str[lineEnd] != '\n') lineEnd++;
		if (lineEnd != i) {
			drawTextLine(f, x, y, align, height, col, str + i, lineEnd - i);
		}
		y += height;
		if (lineEnd == len) {
			break;
		}
		i = lineEnd + 1;
		if (i == len) {
			break;
		}
	}
}
