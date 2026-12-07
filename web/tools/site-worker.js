/*
 * The site on Cloudflare Workers (configuration: web/wrangler.toml): the
 * files of web/dist are served as static assets, which do not run this
 * script, and /proxy is the CORS proxy (cors-proxy.js) on the site's own
 * origin, so the deployment's config.json names it as
 *
 *     { "corsProxy": "/proxy?url={url}" }
 *
 * Only proxied requests run this script (Workers' free plan allows 100,000
 * a day; static asset requests are free and not counted).
 */
import proxy from './cors-proxy.js';

export default {
	async fetch(request, env) {
		const url = new URL(request.url);
		if (url.pathname === '/proxy') {
			return proxy.fetch(request, env);
		}
		return env.ASSETS.fetch(request);
	},
};
