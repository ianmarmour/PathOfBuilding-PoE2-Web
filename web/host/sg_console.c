/*
** The console: output buffer, console variables and commands
** (common/console.cpp, core/core_config.cpp) and the drop-down console
** (ui_console.cpp, toggled with Ctrl+` or Ctrl+F1).
*/
#include "sg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <math.h>

#define CON_MAXLINES 1024
#define CON_MAXLINEMASK (CON_MAXLINES - 1)
#define CON_MAXCVAR 512
#define CON_MAXCMDBUFFER 1024
#define CON_MAXHIST 32
#define CON_INPUTMAX 1024

#define CV_ARCHIVE 0x01
#define CV_READONLY 0x02
#define CV_CLAMP 0x04

typedef struct {
	char* buf;
	int len;
	bool newLine;
} conLine_t;

typedef struct {
	char* name;
	char* strVal;
	char* defVal;
	int intVal;
	int flags;
	int min, max;
} conVar_t;

static struct {
	conLine_t lines[CON_MAXLINES];
	int numLine, first, last, scroll;
	conVar_t cvars[CON_MAXCVAR];
	int numCvar;
	char* cmdBuf[CON_MAXCMDBUFFER];
	int numCmdBuf;
	char hist[CON_MAXHIST][CON_INPUTMAX];
	int numHist, histSel;
	char input[CON_INPUTMAX];
	int inputLen, caret;
} con;

/* ==================== Output buffer ==================== */

static void bufferInit(void)
{
	con.numLine = 1;
	con.lines[0].buf = NULL;
	con.lines[0].len = 0;
	con.lines[0].newLine = false;
	con.first = con.last = con.scroll = 0;
}

static void bufferShutdown(void)
{
	for (int l = 0; l < con.numLine; l++) {
		free(con.lines[l].buf);
		con.lines[l].buf = NULL;
	}
}

static void bufferPrintLine(const char* text)
{
	if (con.lines[con.last].newLine) {
		conLine_t* line;
		if (con.numLine < CON_MAXLINES) {
			line = con.lines + con.numLine++;
		}
		else {
			line = con.lines + con.first;
			free(line->buf);
			con.first = (con.first + 1) & CON_MAXLINEMASK;
		}
		line->len = 0;
		line->buf = NULL;
		line->newLine = false;
		con.last = (con.last + 1) & CON_MAXLINEMASK;
	}
	if (*text) {
		int stlen = (int)strlen(text);
		conLine_t* line = con.lines + con.last;
		line->buf = realloc(line->buf, line->len + stlen + 1);
		memcpy(line->buf + line->len, text, stlen + 1);
		line->len += stlen;
	}
}

void con_Print(const char* text)
{
	js_con_print(text);
	char line[4096];
	int lineLen = 0;
	for (const char* p = text; *p; p++) {
		if (*p == '\n') {
			line[lineLen] = 0;
			bufferPrintLine(line);
			con.lines[con.last].newLine = true;
			lineLen = 0;
		}
		else if (lineLen < (int)sizeof(line) - 1) {
			line[lineLen++] = *p;
		}
	}
	if (lineLen) {
		line[lineLen] = 0;
		bufferPrintLine(line);
	}
	con.scroll = con.last;
}

void con_Printf(const char* fmt, ...)
{
	char text[4096];
	va_list va;
	va_start(va, fmt);
	vsnprintf(text, sizeof(text), fmt, va);
	va_end(va);
	con_Print(text);
}

void con_Warning(const char* fmt, ...)
{
	char text[4096];
	va_list va;
	va_start(va, fmt);
	vsnprintf(text, sizeof(text), fmt, va);
	va_end(va);
	con_Printf("^4Warning: %s\n", text);
}

void con_Clear(void)
{
	bufferShutdown();
	bufferInit();
}

void con_Scroll(int mode)
{
	switch (mode) {
	case 0:
		for (int sc = 0; sc < 4 && con.scroll != con.first; sc++) {
			con.scroll = (con.scroll - 1) & CON_MAXLINEMASK;
		}
		break;
	case 1:
		for (int sc = 0; sc < 4 && con.scroll != con.last; sc++) {
			con.scroll = (con.scroll + 1) & CON_MAXLINEMASK;
		}
		break;
	default:
		con.scroll = con.last;
		break;
	}
}

const char* con_EnumLines(int* index)
{
	if (*index <= -1) {
		*index = con.scroll;
	}
	else if (*index == con.first) {
		return NULL;
	}
	else {
		*index = (*index - 1) & CON_MAXLINEMASK;
	}
	const char* line = con.lines[*index].buf;
	return line ? line : "";
}

/* ==================== Console variables ==================== */

static conVar_t* cvarPtr(const char* name)
{
	for (int i = 0; i < con.numCvar; i++) {
		if (strcasecmp(con.cvars[i].name, name) == 0) {
			return &con.cvars[i];
		}
	}
	return NULL;
}

static void cvarSet(conVar_t* cv, const char* val)
{
	free(cv->strVal);
	cv->intVal = atoi(val);
	if (cv->flags & CV_CLAMP) {
		if (cv->intVal < cv->min) cv->intVal = cv->min;
		if (cv->intVal > cv->max) cv->intVal = cv->max;
		char buf[32];
		snprintf(buf, sizeof(buf), "%d", cv->intVal);
		cv->strVal = sg_strdup(buf);
	}
	else {
		cv->strVal = sg_strdup(val);
	}
}

static conVar_t* cvarAdd(const char* name, int flags, const char* def, int min, int max)
{
	conVar_t* cv = cvarPtr(name);
	if (!cv) {
		if (con.numCvar == CON_MAXCVAR) {
			con_Warning("Reached console variable limit (CON_MAXCVAR)");
			return NULL;
		}
		cv = &con.cvars[con.numCvar++];
		memset(cv, 0, sizeof(*cv));
		cv->name = sg_strdup(name);
		cv->flags = flags;
		cv->defVal = sg_strdup(def);
		cv->min = min;
		cv->max = max;
		cvarSet(cv, def);
	}
	return cv;
}

int con_CvarInt(const char* name)
{
	conVar_t* cv = cvarPtr(name);
	return cv ? cv->intVal : 0;
}

/* ==================== Commands ==================== */

typedef struct {
	int argc;
	char* argv[256];
	char* buf;
} args_t;

static void argsParse(args_t* a, const char* in)
{
	a->argc = 0;
	a->buf = sg_strdup(in);
	char* ptr = a->buf;
	while (*ptr && a->argc < 256) {
		if (*ptr == ' ' || *ptr == '\t' || *ptr == '\r' || *ptr == '\n') {
			ptr++;
		}
		else if (*ptr == '"') {
			a->argv[a->argc++] = ++ptr;
			while (*ptr && *ptr != '"') ptr++;
			if (*ptr) *(ptr++) = 0;
		}
		else {
			a->argv[a->argc++] = ptr++;
			while (*ptr && !(*ptr == ' ' || *ptr == '\t' || *ptr == '\r' || *ptr == '\n')) ptr++;
			if (*ptr) *(ptr++) = 0;
		}
	}
}

typedef struct {
	const char* name;
	int minArgs;
	const char* usage;
	void (*fn)(args_t* a);
} conCmd_t;

static void C_Set(args_t* a)
{
	conVar_t* cv = cvarPtr(a->argv[1]);
	if (!cv) {
		cv = cvarAdd(a->argv[1], 0, a->argv[2], 0, 0);
	}
	else if (cv->flags & CV_READONLY) {
		con_Printf("'%s' is read only.\n", cv->name);
		return;
	}
	if (cv) cvarSet(cv, a->argv[2]);
}

static void C_Toggle(args_t* a)
{
	conVar_t* cv = cvarPtr(a->argv[1]);
	if (!cv) {
		con_Printf("'%s' does not exist.\n", a->argv[1]);
		return;
	}
	cvarSet(cv, cv->intVal ? "0" : "1");
}

static void C_CmdList(args_t* a);

static void C_CvarList(args_t* a)
{
	(void)a;
	for (int i = 0; i < con.numCvar; i++) {
		con_Printf("%s = \"%s\"\n", con.cvars[i].name, con.cvars[i].strVal);
	}
}

static void C_Clear(args_t* a)
{
	(void)a;
	con_Clear();
}

static void C_Exit(args_t* a)
{
	(void)a;
	ui.didExit = true;
	js_exit(NULL);
}

static void C_Restart(args_t* a)
{
	(void)a;
	ui.restartFlag = true;
}

static void C_None(args_t* a)
{
	(void)a;
}

static const conCmd_t conCmds[] = {
	{ "set", 2, "<cvar_name> <cvar_value>", C_Set },
	{ "seta", 2, "<cvar_name> <cvar_value>", C_Set },
	{ "toggle", 1, "<cvar_name>", C_Toggle },
	{ "cmdList", 0, "", C_CmdList },
	{ "cvarList", 0, "", C_CvarList },
	{ "clear", 0, "", C_Clear },
	{ "exit", 0, "", C_Exit },
	{ "quit", 0, "", C_Exit },
	{ "restart", 0, "", C_Restart },
	{ "vid_apply", 0, "", C_None },
	{ "screenshot", 0, "[<format>]", C_None },
};
#define NUM_CMDS (int)(sizeof(conCmds) / sizeof(conCmds[0]))

static void C_CmdList(args_t* a)
{
	(void)a;
	for (int i = 0; i < NUM_CMDS; i++) {
		con_Printf("%s %s\n", conCmds[i].name, conCmds[i].usage);
	}
}

void con_Execute(const char* cmd)
{
	while (*cmd) {
		size_t end = strcspn(cmd, ";\n");
		if (con.numCmdBuf >= CON_MAXCMDBUFFER) {
			con_Warning("console command buffer overflow");
		}
		else {
			char* line = malloc(end + 1);
			memcpy(line, cmd, end);
			line[end] = 0;
			con.cmdBuf[con.numCmdBuf++] = line;
		}
		cmd += end;
		if (*cmd) cmd++;
	}
}

void con_ExecCommands(bool deferUnknown)
{
	int numDefer = 0;
	for (int l = 0; l < con.numCmdBuf; l++) {
		args_t args;
		argsParse(&args, con.cmdBuf[l]);
		if (args.argc == 0) {
			free(args.buf);
			free(con.cmdBuf[l]);
			continue;
		}
		const conCmd_t* cmd = NULL;
		for (int i = 0; i < NUM_CMDS; i++) {
			if (strcasecmp(conCmds[i].name, args.argv[0]) == 0) {
				cmd = &conCmds[i];
				break;
			}
		}
		bool deferred = false;
		if (cmd) {
			if (args.argc < cmd->minArgs + 1) {
				con_Printf("Usage: %s %s\n", cmd->name, cmd->usage);
			}
			else {
				cmd->fn(&args);
			}
		}
		else {
			conVar_t* cv = cvarPtr(args.argv[0]);
			if (cv) {
				if (args.argc >= 2) {
					if (cv->flags & CV_READONLY) {
						con_Printf("'%s' is read only.\n", cv->name);
					}
					else {
						cvarSet(cv, args.argv[1]);
					}
				}
				else {
					con_Printf("'%s' is: \"%s\" default: \"%s\"\n", cv->name, cv->strVal, cv->defVal);
				}
			}
			else if (deferUnknown) {
				con.cmdBuf[numDefer++] = con.cmdBuf[l];
				deferred = true;
			}
			else {
				con_Printf("Unknown command '%s'\n", args.argv[0]);
			}
		}
		free(args.buf);
		if (!deferred) {
			free(con.cmdBuf[l]);
		}
	}
	con.numCmdBuf = numDefer;
}

void con_Init(void)
{
	bufferInit();
	con.histSel = -1;
	cvarAdd("con_fontSize", CV_ARCHIVE | CV_CLAMP, "14", 12, 32);
	cvarAdd("r_compress", CV_ARCHIVE, "0", 0, 0);
	cvarAdd("r_screenshotFormat", CV_ARCHIVE, "jpg", 0, 0);
	cvarAdd("r_layerDebug", CV_ARCHIVE, "0", 0, 0);
	cvarAdd("r_layerOptimize", CV_ARCHIVE | CV_CLAMP, "1", 0, 1);
	cvarAdd("r_layerShuffle", CV_ARCHIVE | CV_CLAMP, "0", 0, 1);
	cvarAdd("r_elideFrames", CV_ARCHIVE | CV_CLAMP, "1", 0, 1);
	cvarAdd("r_drawCull", CV_ARCHIVE | CV_CLAMP, "1", 0, 1);
}

/* ==================== Console input (conInputHandler_c, textBuffer_c) ==================== */

const char* con_Input(int* caret)
{
	*caret = con.caret;
	return con.input;
}

static void setInput(const char* text)
{
	size_t n = strlen(text);
	if (n >= CON_INPUTMAX) n = CON_INPUTMAX - 1;
	memcpy(con.input, text, n);
	con.input[n] = 0;
	con.inputLen = (int)n;
	con.caret = (int)n;
}

void con_ClearInput(void)
{
	con.histSel = -1;
	setInput("");
}

static bool textBufferKeyEvent(int key, int type)
{
	if (type == KE_KEYUP) {
		return false;
	}
	int escLen;
	int len = con.inputLen;
	char* buf = con.input;
	switch (key) {
	case KEY_LEFT:
		if (con.caret > 0) {
			con.caret--;
			if (con.caret > 2 && (escLen = sg_IsColorEscape(&buf[con.caret - 1]))) {
				con.caret -= escLen;
			}
		}
		return true;
	case KEY_RIGHT:
		if (con.caret < len) {
			con.caret++;
			if (len - con.caret > 2 && (escLen = sg_IsColorEscape(&buf[con.caret]))) {
				con.caret += escLen;
			}
		}
		return true;
	case KEY_HOME:
		con.caret = 0;
		return true;
	case KEY_END:
		con.caret = len;
		return true;
	case KEY_BACK:
		if (len && con.caret) {
			memmove(buf + con.caret - 1, buf + con.caret, len - con.caret + 1);
			con.caret--;
			con.inputLen--;
		}
		return true;
	case KEY_DELETE:
		if (len && con.caret < len) {
			memmove(buf + con.caret, buf + con.caret + 1, len - con.caret);
			con.inputLen--;
		}
		return true;
	default:
		if (type == KE_CHAR && key >= 32 && key < 256 && len < CON_INPUTMAX - 1) {
			memmove(buf + con.caret + 1, buf + con.caret, len - con.caret + 1);
			buf[con.caret++] = (char)key;
			con.inputLen++;
			return true;
		}
		break;
	}
	return false;
}

void con_InputKeyEvent(int key, int type)
{
	if (type == KE_KEYDOWN) {
		switch (key) {
		case KEY_PGUP:
		case KEY_MWHEELUP:
			con_Scroll(0);
			return;
		case KEY_PGDN:
		case KEY_MWHEELDOWN:
			con_Scroll(1);
			return;
		case KEY_UP:
			if (con.histSel < con.numHist - 1) {
				con.histSel++;
				setInput(con.hist[con.histSel]);
			}
			return;
		case KEY_DOWN:
			if (con.histSel > 0) {
				con.histSel--;
				setInput(con.hist[con.histSel]);
			}
			else if (con.histSel == 0) {
				con_ClearInput();
			}
			return;
		case KEY_TAB:
			if (con.inputLen) {
				const char* match[NUM_CMDS + CON_MAXCVAR];
				int num = 0;
				for (int i = 0; i < NUM_CMDS; i++) {
					if (strncasecmp(conCmds[i].name, con.input, con.inputLen) == 0) match[num++] = conCmds[i].name;
				}
				for (int i = 0; i < con.numCvar; i++) {
					if (strncasecmp(con.cvars[i].name, con.input, con.inputLen) == 0) match[num++] = con.cvars[i].name;
				}
				if (num == 1) {
					char buf[CON_INPUTMAX];
					snprintf(buf, sizeof(buf), "%s ", match[0]);
					setInput(buf);
				}
				else if (num > 1) {
					con_Printf("]%s\n", con.input);
					size_t minLen = (size_t)-1;
					for (int m = 0; m < num; m++) {
						con_Printf("  %s\n", match[m]);
						if (strlen(match[m]) < minLen) minLen = strlen(match[m]);
					}
					char buf[CON_INPUTMAX];
					size_t n = 0;
					for (; n < minLen && n < sizeof(buf) - 1; n++) {
						char c = match[0][n];
						bool ok = true;
						for (int m = 1; m < num; m++) {
							if (match[m][n] != c) ok = false;
						}
						if (!ok) break;
						buf[n] = c;
					}
					buf[n] = 0;
					setInput(buf);
				}
			}
			return;
		case KEY_RETURN:
			if (con.inputLen) {
				con_Printf("]%s\n", con.input);
				con_Execute(con.input);
				if (con.numHist == 0 || strcasecmp(con.hist[0], con.input) != 0) {
					if (con.numHist < CON_MAXHIST) con.numHist++;
					for (int h = con.numHist - 1; h > 0; h--) {
						memcpy(con.hist[h], con.hist[h - 1], CON_INPUTMAX);
					}
					memcpy(con.hist[0], con.input, CON_INPUTMAX);
				}
				con_ClearInput();
			}
			return;
		}
	}
	textBufferKeyEvent(key, type);
}

/* ==================== UI console (ui_console.cpp) ==================== */

#define UI_CONMOVETIME 100.0f

static enum { MODE_UP, MODE_MV_DOWN, MODE_DOWN, MODE_MV_UP } conMode = MODE_UP;
static int conMoveStart;

static void conuiToggle(void)
{
	switch (conMode) {
	case MODE_UP:
		conMode = MODE_MV_DOWN;
		conMoveStart = sys_GetTime();
		break;
	case MODE_DOWN:
		conMode = MODE_MV_UP;
		conMoveStart = sys_GetTime();
		con_Scroll(2);
		break;
	default:
		break;
	}
}

bool conui_KeyEvent(int key, int type)
{
	if (type == KE_KEYDOWN && (key == '`' || key == KEY_F1) && sys_IsKeyDown(KEY_CTRL)) {
		conuiToggle();
		return true;
	}
	if (conMode == MODE_MV_DOWN || conMode == MODE_DOWN) {
		con_InputKeyEvent(key, type);
		return true;
	}
	return false;
}

void conui_Render(void)
{
	float uiw = (float)r_VirtualScreenWidth();
	float uih = (float)r_VirtualScreenHeight();
	float y = floorf(uih / 2.0f);
	int movetime = sys_GetTime() - conMoveStart;
	switch (conMode) {
	case MODE_UP:
		return;
	case MODE_MV_DOWN:
		if (movetime >= UI_CONMOVETIME) {
			conMode = MODE_DOWN;
		}
		else {
			y *= movetime / UI_CONMOVETIME;
		}
		break;
	case MODE_MV_UP:
		if (movetime >= UI_CONMOVETIME) {
			conMode = MODE_UP;
			con_ClearInput();
			return;
		}
		else {
			y *= 1 - movetime / UI_CONMOVETIME;
		}
		break;
	default:
		break;
	}
	int fontSize = con_CvarInt("con_fontSize");
	float backHeight = y + fontSize;
	static const float black[4] = { 0, 0, 0, 1 };
	static const float white[4] = { 1, 1, 1, 1 };
	static const float green[4] = { 0, 1, 0, 1 };
	r_DrawColor(black);
	r_DrawImage(NULL, 0, 0, uiw, backHeight, 0, 0, 1, 1, 0);
	r_DrawColorDword(0xFF007700);
	r_DrawImage(NULL, 0, backHeight - fontSize / 2.0f, uiw, fontSize / 2.0f, 0, 0, 1, 1, 0);
	float basey = y - (float)fontSize;
	float liney = basey;
	r_DrawString(0, liney, F_RIGHT, fontSize, green, F_FIXED, "SimpleGraphic (web)");
	liney -= fontSize;
	int memTotal = ui.L ? lua_gc(ui.L, LUA_GCCOUNT, 0) : 0;
	for (unsigned i = 0; i < ui.subScriptSize; i++) {
		if (ui.subScriptList[i]) {
			memTotal += (int)ss_GetScriptMemory(ui.subScriptList[i]);
		}
	}
	char buf[CON_INPUTMAX + 64];
	snprintf(buf, sizeof(buf), "%dkB used by Lua", memTotal);
	r_DrawString(0, liney, F_RIGHT, fontSize, white, F_FIXED, buf);
	liney = basey - fontSize;
	int index = -1;
	const char* l;
	while (liney >= 0 && (l = con_EnumLines(&index))) {
		r_DrawString(0, liney, F_LEFT, fontSize, white, F_FIXED, l);
		liney -= fontSize;
	}
	size_t caretPad = 0;
	for (int c = 0; c < con.caret; c++) {
		int escLen = sg_IsColorEscape(&con.input[c]);
		if (escLen) {
			c += escLen - 1;
		}
		else {
			++caretPad;
		}
	}
	if (caretPad > sizeof(buf) - 2) caretPad = sizeof(buf) - 2;
	memset(buf, ' ', caretPad);
	buf[caretPad] = '_';
	buf[caretPad + 1] = 0;
	r_DrawString(0, basey, F_LEFT, fontSize, white, F_FIXED, "]");
	r_DrawString(fontSize * 0.66f, basey, F_LEFT, fontSize, white, F_FIXED, con.input);
	r_DrawString(fontSize * 0.66f, basey, F_LEFT, fontSize, white, F_FIXED, buf);
}
