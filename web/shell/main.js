/*
 * Main thread: owns the page. The program runs in a worker (worker.js) that
 * renders to this page's canvas through an OffscreenCanvas; this thread
 * forwards input, window state and clipboard contents to it, and carries
 * out what only a page can do (clipboard writes, opening links, the title).
 *
 * Input is translated the way SimpleGraphic translates GLFW input
 * (sys_video.cpp, sys_main.cpp), so the program sees the same key events
 * as natively.
 */

// SimpleGraphic key codes (keylist.h); printable keys are their character
const KEY = {
	LMOUSE: 128, MMOUSE: 129, RMOUSE: 130, MOUSE4: 131, MOUSE5: 132,
	MWHEELUP: 133, MWHEELDOWN: 134, BACK: 135, TAB: 136, RETURN: 137,
	ESCAPE: 138, SHIFT: 139, CTRL: 140, ALT: 141, PAUSE: 142, PGUP: 143,
	PGDN: 144, END: 145, HOME: 146, PRINTSCRN: 147, INSERT: 148, DELETE: 149,
	UP: 150, DOWN: 151, LEFT: 152, RIGHT: 153, F1: 154, NUMLOCK: 169, SCROLL: 170,
};
const KE_KEYDOWN = 0, KE_KEYUP = 1, KE_CHAR = 2, KE_DBLCLK = 3;

// GlfwKeyToKey: non-printable keys, by physical key (KeyboardEvent.code)
const CODE_KEYS = {
	Backspace: KEY.BACK, Tab: KEY.TAB, Enter: KEY.RETURN, NumpadEnter: KEY.RETURN,
	ShiftLeft: KEY.SHIFT, ShiftRight: KEY.SHIFT, ControlLeft: KEY.CTRL, ControlRight: KEY.CTRL,
	AltLeft: KEY.ALT, AltRight: KEY.ALT, Pause: KEY.PAUSE, Escape: KEY.ESCAPE,
	Space: 0x20, PageUp: KEY.PGUP, PageDown: KEY.PGDN, End: KEY.END, Home: KEY.HOME,
	ArrowLeft: KEY.LEFT, ArrowUp: KEY.UP, ArrowRight: KEY.RIGHT, ArrowDown: KEY.DOWN,
	PrintScreen: KEY.PRINTSCRN, Insert: KEY.INSERT, Delete: KEY.DELETE,
	NumLock: KEY.NUMLOCK, ScrollLock: KEY.SCROLL,
	Numpad0: 0x30, NumpadSubtract: 0x2D, NumpadAdd: 0x2B,
};
// Printable keys, by the character of the key in the US layout
const US_CHARS = {
	Semicolon: ';', Equal: '=', Comma: ',', Minus: '-', Period: '.', Slash: '/',
	Backquote: '`', BracketLeft: '[', Backslash: '\\', BracketRight: ']', Quote: '\'',
	IntlBackslash: '\\',
};
// GLFW key → character, for the printable keys GLFW knows (GLFW has no plus key: '=' is '+')
const GLFW_PRINTABLE = { ';': ';', '=': '+', ',': ',', '-': '-', '.': '.', '/': '/', '`': '`',
	'[': '[', '\\': '\\', ']': ']', '\'': '\'' };
// GlfwKeyExtraChar
const EXTRA_CHAR = { Backspace: 8, Tab: 9, Enter: 13, NumpadEnter: 13, Escape: 27 };

const canvas = document.getElementById('pob');
const overlay = document.getElementById('overlay');
const statusText = document.getElementById('status');
const progressBar = document.getElementById('progress');

let worker;
let layoutMap = null;
let clipboardText = '';
let pendingPasteKey = null;
let lastClick = null;
let cursor = null;
let cssW = 0, cssH = 0, fbW = 0, fbH = 0;
let exited = false;

function post(msg, transfer) {
	if (worker && !exited) {
		worker.postMessage(msg, transfer || []);
	}
}

function showStatus(text, fraction) {
	overlay.hidden = false;
	statusText.textContent = text;
	if (fraction == null) {
		progressBar.hidden = true;
	} else {
		progressBar.hidden = false;
		progressBar.value = fraction;
	}
}

function showExit(message) {
	exited = true;
	overlay.hidden = false;
	overlay.classList.add('exit');
	progressBar.hidden = true;
	statusText.textContent = message || 'Path of Building has exited.';
	const reload = document.createElement('button');
	reload.textContent = 'Restart';
	reload.onclick = () => location.reload();
	statusText.appendChild(document.createElement('br'));
	statusText.appendChild(reload);
}

// ---------- Window size ----------

function sendResize(w, h, pw, ph) {
	if (w === cssW && h === cssH && pw === fbW && ph === fbH) {
		return;
	}
	cssW = w; cssH = h; fbW = pw; fbH = ph;
	post({ type: 'resize', cssW, cssH, fbW, fbH, dpr: fbW / Math.max(1, cssW) || devicePixelRatio });
}

function observeSize() {
	const ro = new ResizeObserver((entries) => {
		for (const entry of entries) {
			const css = entry.contentBoxSize ? entry.contentBoxSize[0] : null;
			const w = css ? css.inlineSize : entry.contentRect.width;
			const h = css ? css.blockSize : entry.contentRect.height;
			let pw, ph;
			if (entry.devicePixelContentBoxSize) {
				pw = entry.devicePixelContentBoxSize[0].inlineSize;
				ph = entry.devicePixelContentBoxSize[0].blockSize;
			} else {
				pw = Math.round(w * devicePixelRatio);
				ph = Math.round(h * devicePixelRatio);
			}
			sendResize(Math.round(w), Math.round(h), Math.max(1, pw), Math.max(1, ph));
		}
	});
	try {
		ro.observe(canvas, { box: 'device-pixel-content-box' });
	} catch {
		ro.observe(canvas);
	}
}

// ---------- Window state ----------

let cursorOver = false;
function sendFocus() {
	post({
		type: 'focus',
		visible: document.visibilityState === 'visible',
		active: document.hasFocus(),
		cursorOver,
	});
}

// ---------- Mouse ----------

function cursorPos(e) {
	const rect = canvas.getBoundingClientRect();
	const sx = rect.width > 0 ? fbW / rect.width : devicePixelRatio;
	const sy = rect.height > 0 ? fbH / rect.height : devicePixelRatio;
	// GLFW reports window coordinates; SimpleGraphic floors them
	return { x: Math.floor((e.clientX - rect.left) * sx), y: Math.floor((e.clientY - rect.top) * sy) };
}

function sendCursor(e) {
	cursor = cursorPos(e);
	post({ type: 'cursor', x: cursor.x, y: cursor.y });
}

const MOUSE_BUTTONS = [KEY.LMOUSE, KEY.MMOUSE, KEY.RMOUSE, KEY.MOUSE4, KEY.MOUSE5];

function onPointerDown(e) {
	if (e.pointerType === 'touch') {
		return;
	}
	const key = MOUSE_BUTTONS[e.button];
	if (key === undefined) {
		return;
	}
	e.preventDefault();
	canvas.focus({ preventScroll: true });
	try {
		canvas.setPointerCapture(e.pointerId);
	} catch { /* pointer already released */ }
	sendCursor(e);
	// Double click: same button within 500 ms and 5 pixels (sys_video.cpp)
	let type = KE_KEYDOWN;
	const now = performance.now();
	if (lastClick && lastClick.key === key && now - lastClick.time <= 500 &&
		Math.abs(lastClick.x - cursor.x) <= 5 && Math.abs(lastClick.y - cursor.y) <= 5) {
		type = KE_DBLCLK;
		lastClick = null;
	} else {
		lastClick = { key, time: now, x: cursor.x, y: cursor.y };
	}
	post({ type: 'key', key, event: type });
}

function onPointerUp(e) {
	if (e.pointerType === 'touch') {
		return;
	}
	const key = MOUSE_BUTTONS[e.button];
	if (key === undefined) {
		return;
	}
	e.preventDefault();
	sendCursor(e);
	post({ type: 'key', key, event: KE_KEYUP });
}

// Touch: a tap or drag acts as the left button
const touches = new Map();
function onTouchPointer(e) {
	if (e.pointerType !== 'touch') {
		return;
	}
	e.preventDefault();
	if (e.type === 'pointerdown') {
		if (touches.size === 0) {
			touches.set(e.pointerId, true);
			sendCursor(e);
			post({ type: 'key', key: KEY.LMOUSE, event: KE_KEYDOWN });
		}
	} else if (e.type === 'pointermove') {
		if (touches.has(e.pointerId)) {
			sendCursor(e);
		}
	} else if (touches.delete(e.pointerId)) {
		sendCursor(e);
		post({ type: 'key', key: KEY.LMOUSE, event: KE_KEYUP });
	}
}

// One wheel step per mouse wheel notch. Precise devices (touchpads) send
// many small deltas: those are accumulated into steps.
let wheelAccum = 0;
let wheelResetTimer = 0;
function onWheel(e) {
	e.preventDefault();
	sendCursor(e);
	let steps = 0;
	if (e.deltaMode !== 0 || Math.abs(e.deltaY) >= 50) {
		wheelAccum = 0;
		steps = Math.sign(e.deltaY);
	} else {
		if (Math.sign(e.deltaY) !== Math.sign(wheelAccum)) {
			wheelAccum = 0;
		}
		wheelAccum += e.deltaY;
		while (Math.abs(wheelAccum) >= 50) {
			steps += Math.sign(wheelAccum);
			wheelAccum -= 50 * Math.sign(wheelAccum);
		}
		clearTimeout(wheelResetTimer);
		wheelResetTimer = setTimeout(() => { wheelAccum = 0; }, 200);
	}
	const key = steps < 0 ? KEY.MWHEELUP : KEY.MWHEELDOWN;
	for (let i = 0; i < Math.abs(steps); i++) {
		post({ type: 'key', key, event: KE_KEYDOWN });
		post({ type: 'key', key, event: KE_KEYUP });
	}
}

// ---------- Keyboard ----------

function keyForEvent(e) {
	const code = e.code;
	if (code in CODE_KEYS) {
		return CODE_KEYS[code];
	}
	const f = /^F(\d+)$/.exec(code);
	if (f) {
		const n = +f[1];
		return n >= 1 && n <= 15 ? KEY.F1 + n - 1 : 0;
	}
	// Printable keys follow the keyboard layout, as ImGui_ImplGlfw's
	// TranslateUntranslatedKey does: the unshifted character of the key
	let ch = layoutMap ? layoutMap.get(code) : undefined;
	if (ch === undefined) {
		if (/^Key[A-Z]$/.test(code)) {
			ch = (e.key.length === 1 && /[a-z]/i.test(e.key)) ? e.key.toLowerCase() : code[3].toLowerCase();
		} else if (/^Digit\d$/.test(code)) {
			ch = code[5];
		} else {
			ch = US_CHARS[code];
		}
	}
	if (ch === undefined || ch.length !== 1) {
		return 0;
	}
	ch = ch.toLowerCase();
	if (ch >= 'a' && ch <= 'z') {
		return ch.charCodeAt(0);
	}
	if (ch >= '0' && ch <= '9') {
		return ch.charCodeAt(0);
	}
	if (ch in GLFW_PRINTABLE) {
		return GLFW_PRINTABLE[ch].charCodeAt(0);
	}
	return 0;
}

// Browser shortcuts the page keeps: everything else goes to the program
function browserKeeps(e) {
	if (e.code === 'F12' || e.code === 'F11') {
		return true;
	}
	const mod = e.ctrlKey || e.metaKey;
	if (mod && e.shiftKey && (e.code === 'KeyI' || e.code === 'KeyJ' || e.code === 'KeyC')) {
		return true;   // developer tools
	}
	if (mod && (e.code === 'KeyW' || e.code === 'KeyT' || e.code === 'KeyN' || e.code === 'Tab')) {
		return true;
	}
	return false;
}

function isPasteShortcut(e) {
	return ((e.ctrlKey || e.metaKey) && e.code === 'KeyV') || (e.shiftKey && e.code === 'Insert');
}

function sendKeyDown(e, key) {
	post({ type: 'key', key, event: KE_KEYDOWN });
	if (EXTRA_CHAR[e.code] !== undefined) {
		post({ type: 'key', key: EXTRA_CHAR[e.code], event: KE_CHAR });
	}
}

function onKeyDown(e) {
	if (e.isComposing || inLogin(e)) {
		return;
	}
	const key = keyForEvent(e);
	if (browserKeeps(e)) {
		return;
	}
	if (isPasteShortcut(e)) {
		// Let the browser fire the paste event, which carries the clipboard
		// contents; the key goes to the program once they are known
		if (key) {
			if (pendingPasteKey) {
				flushPasteKey();
			}
			pendingPasteKey = { e, key, timer: setTimeout(flushPasteKey, 150) };
		}
		return;
	}
	e.preventDefault();
	if (key) {
		sendKeyDown(e, key);
	}
	// Text input (GLFW's character callback): no characters with Ctrl, except AltGr
	const altGr = e.getModifierState && e.getModifierState('AltGraph');
	if ([...e.key].length === 1 && (!(e.ctrlKey || e.metaKey) || altGr)) {
		post({ type: 'key', key: e.key.codePointAt(0), event: KE_CHAR });
	}
}

function flushPasteKey() {
	if (!pendingPasteKey) {
		return;
	}
	const { e, key, timer } = pendingPasteKey;
	pendingPasteKey = null;
	clearTimeout(timer);
	post({ type: 'clipboard', text: clipboardText });
	sendKeyDown(e, key);
}

function onKeyUp(e) {
	if (inLogin(e) || browserKeeps(e)) {
		return;
	}
	const key = keyForEvent(e);
	if (!isPasteShortcut(e)) {
		e.preventDefault();
	} else if (pendingPasteKey) {
		flushPasteKey();
	}
	if (key) {
		post({ type: 'key', key, event: KE_KEYUP });
	}
}

function onPaste(e) {
	if (inLogin(e)) {
		return;
	}
	const text = e.clipboardData ? e.clipboardData.getData('text/plain') : '';
	e.preventDefault();
	clipboardText = text;
	post({ type: 'clipboard', text });
	flushPasteKey();
}

async function refreshClipboard() {
	// Read the clipboard where the browser allows it without asking
	try {
		if (!navigator.permissions || !navigator.clipboard || !navigator.clipboard.readText) {
			return;
		}
		const state = await navigator.permissions.query({ name: 'clipboard-read' });
		if (state.state === 'granted') {
			const text = await navigator.clipboard.readText();
			if (text !== clipboardText) {
				clipboardText = text;
				post({ type: 'clipboard', text });
			}
		}
	} catch { /* not supported */ }
}

async function writeClipboard(text) {
	clipboardText = text;
	try {
		await navigator.clipboard.writeText(text);
		return;
	} catch { /* fall back below */ }
	const ta = document.createElement('textarea');
	ta.value = text;
	ta.style.position = 'fixed';
	ta.style.opacity = '0';
	document.body.appendChild(ta);
	ta.select();
	try {
		document.execCommand('copy');
	} catch { /* nothing more to try */ }
	ta.remove();
	canvas.focus({ preventScroll: true });
}

// ---------- Logins (local servers) ----------

// A pathofexile.com login ends with a redirect to http://localhost:<port>,
// where the desktop application listens (src/LaunchServer.lua). A page
// cannot listen there, so the user pastes the address the browser was sent
// to, and the program's server receives it as that request.
const login = document.getElementById('login');
const loginInput = login.querySelector('input');
const loginError = login.querySelector('.error');
let loginPort = 0;

function isLoginAddress(text) {
	try {
		const u = new URL(text.trim());
		return (u.hostname === 'localhost' || u.hostname === '127.0.0.1') &&
			(u.searchParams.has('code') || u.searchParams.has('error'));
	} catch {
		return false;
	}
}

function showLogin(port, on) {
	if (!on) {
		if (port === loginPort) {
			loginPort = 0;
			login.hidden = true;
			canvas.focus({ preventScroll: true });
		}
		return;
	}
	loginPort = port;
	loginInput.value = '';
	loginError.hidden = true;
	document.getElementById('login-address').textContent = `http://localhost:${port}`;
	login.hidden = false;
	loginInput.focus({ preventScroll: true });
}

function submitLogin(url) {
	if (!loginPort) {
		return;
	}
	post({ type: 'redirect', port: loginPort, url });
	loginPort = 0;
	login.hidden = true;
	canvas.focus({ preventScroll: true });
}

login.querySelector('form').addEventListener('submit', (e) => {
	e.preventDefault();
	const text = loginInput.value.trim();
	if (!isLoginAddress(text)) {
		loginError.textContent = 'That is not the address of the page the login ended on (it begins with http://localhost and contains "code=").';
		loginError.hidden = false;
		return;
	}
	submitLogin(text);
});
login.querySelector('[data-cancel]').addEventListener('click', () => submitLogin(null));
// Pasting the address is enough: no need to press Continue
loginInput.addEventListener('paste', (e) => {
	const text = e.clipboardData ? e.clipboardData.getData('text/plain') : '';
	if (isLoginAddress(text)) {
		e.preventDefault();
		submitLogin(text.trim());
	}
});
login.querySelector('[data-paste]').addEventListener('click', async () => {
	// Reading the clipboard on a click: the browser may ask first
	try {
		const text = await navigator.clipboard.readText();
		if (isLoginAddress(text)) {
			submitLogin(text.trim());
			return;
		}
		loginInput.value = text;
		loginError.textContent = 'The clipboard does not hold the address of the page the login ended on: copy it from that tab\'s address bar.';
	} catch {
		loginError.textContent = 'The browser did not allow reading the clipboard: paste the address with Ctrl+V.';
		loginInput.focus({ preventScroll: true });
	}
	loginError.hidden = false;
});

async function checkClipboardForLogin() {
	// Coming back from the login: take the address from the clipboard where
	// the browser allows reading it without asking, and otherwise be ready
	// for Ctrl+V
	if (!loginPort) {
		return;
	}
	loginInput.focus({ preventScroll: true });
	if (!navigator.permissions || !navigator.clipboard) {
		return;
	}
	try {
		const state = await navigator.permissions.query({ name: 'clipboard-read' });
		if (state.state === 'granted') {
			const text = await navigator.clipboard.readText();
			if (isLoginAddress(text)) {
				submitLogin(text.trim());
			}
		}
	} catch { /* not supported */ }
}

function inLogin(e) {
	return e.target instanceof Node && login.contains(e.target);
}

// ---------- Worker ----------

function onWorkerMessage(e) {
	const msg = e.data;
	switch (msg.type) {
	case 'status':
		showStatus(msg.text, msg.progress);
		break;
	case 'ready':
		overlay.hidden = true;
		canvas.focus({ preventScroll: true });
		break;
	case 'title':
		document.title = msg.title;
		break;
	case 'copy':
		writeClipboard(msg.text);
		break;
	case 'openURL':
		window.open(msg.url, '_blank', 'noopener');
		break;
	case 'listen':
		showLogin(msg.port, msg.on);
		break;
	case 'exit':
		showExit(msg.message);
		worker.terminate();
		break;
	case 'log':
		console.log(msg.text);
		break;
	}
}

async function start() {
	if (!canvas.transferControlToOffscreen) {
		showExit('This browser does not support OffscreenCanvas, which Path of Building needs. Please use a current version of Chrome, Edge, Firefox or Safari.');
		return;
	}
	// The wasm uses try_table exception handling (Chrome 137, Firefox 131,
	// Safari 18.4): a function holding an empty try_table
	if (!WebAssembly.validate(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0, 1, 4, 1, 96, 0, 0, 3, 2, 1, 0,
		10, 8, 1, 6, 0, 31, 64, 0, 11, 11]))) {
		showExit('This browser is too old for Path of Building. Please update to a current version of Chrome, Edge, Firefox or Safari.');
		return;
	}
	if (navigator.keyboard && navigator.keyboard.getLayoutMap) {
		try {
			layoutMap = await navigator.keyboard.getLayoutMap();
			navigator.keyboard.addEventListener?.('layoutchange', async () => {
				layoutMap = await navigator.keyboard.getLayoutMap();
			});
		} catch { /* not allowed here */ }
	}
	const rect = canvas.getBoundingClientRect();
	cssW = Math.max(1, Math.round(rect.width));
	cssH = Math.max(1, Math.round(rect.height));
	fbW = Math.max(1, Math.round(rect.width * devicePixelRatio));
	fbH = Math.max(1, Math.round(rect.height * devicePixelRatio));
	const offscreen = canvas.transferControlToOffscreen();
	worker = new Worker(new URL('worker.js', import.meta.url), { type: 'module', name: 'Path of Building' });
	worker.onmessage = onWorkerMessage;
	worker.onerror = (e) => showExit(`The program failed to start: ${e.message || 'worker error'}`);
	worker.postMessage({
		type: 'init',
		canvas: offscreen,
		cssW, cssH, fbW, fbH,
		dpr: devicePixelRatio,
		visible: document.visibilityState === 'visible',
		active: document.hasFocus(),
		params: Object.fromEntries(new URLSearchParams(location.search)),
	}, [offscreen]);
	observeSize();

	canvas.addEventListener('pointerdown', (e) => (e.pointerType === 'touch' ? onTouchPointer(e) : onPointerDown(e)));
	canvas.addEventListener('pointerup', (e) => (e.pointerType === 'touch' ? onTouchPointer(e) : onPointerUp(e)));
	canvas.addEventListener('pointercancel', onTouchPointer);
	canvas.addEventListener('pointermove', (e) => {
		if (e.pointerType === 'touch') {
			onTouchPointer(e);
		} else {
			sendCursor(e);
		}
	});
	canvas.addEventListener('pointerenter', (e) => { cursorOver = true; sendCursor(e); sendFocus(); });
	canvas.addEventListener('pointerleave', () => { cursorOver = false; sendFocus(); });
	canvas.addEventListener('wheel', onWheel, { passive: false });
	canvas.addEventListener('contextmenu', (e) => e.preventDefault());
	// The back/forward mouse buttons must not navigate
	window.addEventListener('mouseup', (e) => { if (e.button === 3 || e.button === 4) e.preventDefault(); });
	window.addEventListener('keydown', onKeyDown);
	window.addEventListener('keyup', onKeyUp);
	document.addEventListener('paste', onPaste);
	window.addEventListener('focus', () => { sendFocus(); refreshClipboard(); checkClipboardForLogin(); });
	window.addEventListener('blur', () => {
		sendFocus();
		// GLFW releases held keys when the window loses focus
		post({ type: 'releaseKeys' });
	});
	document.addEventListener('visibilitychange', sendFocus);
	window.addEventListener('pagehide', () => post({ type: 'pagehide' }));
	// Closing the window: the browser asks the user to confirm (as the
	// program could have unsaved changes), and the program is asked whether
	// it can exit, which shows its own save prompt if there are unsaved
	// changes for when the user stays on the page
	window.addEventListener('beforeunload', (e) => {
		if (!exited) {
			e.preventDefault();
			e.returnValue = '';
			post({ type: 'closeRequest' });
		}
	});
	refreshClipboard();
}

start();
