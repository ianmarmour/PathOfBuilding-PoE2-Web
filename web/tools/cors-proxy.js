/*
 * Reference CORS proxy for the browser version: lets the program reach the
 * sites it talks to (build sharing sites, pathofexile.com) that do not
 * allow requests from other web pages. The desktop application has no such
 * restriction; in the browser, a request that fails for this reason is
 * repeated through the proxy named in the deployment's config.json:
 *
 *     { "corsProxy": "https://proxy.example.com/?url={url}" }
 *
 * This file is a standard fetch handler (export default { fetch }): deploy
 * it as a Cloudflare Worker (from web/tools: npx wrangler deploy, with
 * wrangler.toml), on Deno Deploy, or with Bun. Requests go only to the hosts
 * below (those Path of Building's code contacts), so it is not an open
 * proxy. Set the ALLOWED_ORIGIN variable (wrangler.toml, or the environment)
 * to the deployment's origin, e.g. https://you.github.io, to accept
 * requests only from it. tools/site-worker.js serves it with the site
 * itself, at /proxy on the site's own origin.
 *
 * Headers a web page cannot set (User-Agent, Cookie, Referer) are sent by
 * the page as X-Pob-<name> and forwarded under their own names.
 */

const HOSTS = [
	'pathofexile.com', 'www.pathofexile.com', 'api.pathofexile.com', 'web.poecdn.com',
	'pobb.in', 'poe.ninja', 'maxroll.gg', 'poe2db.tw', 'pastebin.com', 'pastebinp.com',
	'pobarchives.com', 'poeurl.com',
];
const FORWARDED = ['user-agent', 'cookie', 'referer'];

function allowedOrigin(env) {
	return (env && env.ALLOWED_ORIGIN) || globalThis.process?.env?.ALLOWED_ORIGIN || '*';
}

function cors(headers, origin, allowed) {
	headers.set('Access-Control-Allow-Origin', allowed === '*' ? '*' : origin);
	headers.set('Access-Control-Expose-Headers', '*');
	headers.set('Vary', 'Origin');
	return headers;
}

export default {
	async fetch(request, env) {
		const origin = request.headers.get('Origin') || '';
		const allowed = allowedOrigin(env);
		// (a same-origin GET carries no Origin header: served with the site,
		// see site-worker.js)
		const sameOrigin = !origin && request.headers.get('Sec-Fetch-Site') === 'same-origin';
		if (allowed !== '*' && origin !== allowed && !sameOrigin) {
			return new Response('Origin not allowed', { status: 403 });
		}
		if (request.method === 'OPTIONS') {
			return new Response(null, {
				status: 204,
				headers: cors(new Headers({
					'Access-Control-Allow-Methods': 'GET, POST, PUT, DELETE, HEAD',
					'Access-Control-Allow-Headers': request.headers.get('Access-Control-Request-Headers') || '*',
					'Access-Control-Max-Age': '86400',
				}), origin, allowed),
			});
		}
		let target;
		try {
			target = new URL(new URL(request.url).searchParams.get('url'));
		} catch {
			return new Response('Missing or bad url parameter', { status: 400 });
		}
		if (!/^https?:$/.test(target.protocol) || !HOSTS.includes(target.hostname)) {
			return new Response('Host not allowed', { status: 403 });
		}
		const headers = new Headers();
		for (const [name, value] of request.headers) {
			const n = name.toLowerCase();
			if (n.startsWith('x-pob-') && FORWARDED.includes(n.slice(6))) {
				headers.set(n.slice(6), value);
			} else if (n === 'content-type' || n === 'accept' || n === 'authorization' || n === 'x-requested-with') {
				headers.set(n, value);
			}
		}
		if (!headers.has('user-agent')) {
			// As curl, which always sends one (some sites refuse requests without)
			headers.set('user-agent', 'Path of Building');
		}
		const hasBody = request.method !== 'GET' && request.method !== 'HEAD';
		const res = await fetch(target, {
			method: request.method,
			headers,
			body: hasBody ? await request.arrayBuffer() : undefined,
			redirect: 'follow',
		});
		const out = new Headers(res.headers);
		out.delete('set-cookie');
		out.delete('content-encoding');
		out.delete('content-length');
		if (res.redirected) {
			out.set('X-Pob-Final-Url', res.url);
		}
		return new Response(res.body, { status: res.status, statusText: res.statusText, headers: cors(out, origin, allowed) });
	},
};
