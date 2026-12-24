# Public WWW

The public site serves static content for `txing.dev`. Office handles
authentication. The public site has no Cognito callbacks or AWS credentials.

## Current Scope

- handwritten `txing.dev` landing page with links to the six guide chapters
- searchable architecture guide at `/docs/` in the local preview
- sign-in link to the office SPA
- Cloudflare Pages Git publishing
- no Vite project, frontend package manager or site version field

The sign-in link points to `https://office.txing.dev/?signin=1`. The office SPA
then starts the PKCE Cognito flow from the office origin, so Cognito returns to
`https://office.txing.dev/`.

## Architecture guide

The [guide](../../www/guide/index.md) explains the pattern to developers
using the reference implementation. Keep the chapter order and URLs aligned
with the [homepage](../../www/index.html) and [Zensical navigation](../../www/zensical.toml).
Link to the owning engineering guides and contracts on GitHub for implementation
details and procedures.

From the repository root, build and serve a local preview with Just and uv.

```sh
just www::guide
python3 -m http.server 5174 --bind 127.0.0.1 --directory tmp/www/site
```

Start at [the homepage](http://127.0.0.1:5174/) or [the guide](http://127.0.0.1:5174/docs/).
Use HTTP so the browser can load the local search index. The guide logo
returns to the homepage. Rebuild after source edits and refresh the browser.

The [recipe](../../tools/just/www.just) stages the Markdown, existing brand
assets and [six graphs](../ontology-architecture.md#ontology-visualization)
under `tmp/www/`. Stock Zensical builds `site/docs/` with its slate and cyan
palette. The preview also serves the original Turtle documents under
`/ontology/`. Python's file server ignores Pages redirects and headers.

Run `just www::test-guide` to rebuild in strict mode and check navigation,
canonical URLs, graph and source links, assets and indexed search terms.
The existing `just www::dev` serves only the raw landing page.

## Ontology publication

`just www::guide` also generates the [Turtle-first publication](../ontology-architecture.md#turtle-first-publication)
in `tmp/www/site/`. The publisher reads the current ontology declarations
after the guide build so it can detect collisions with existing URLs. Keep
`_redirects` generated. The [Turtle header](../../www/_headers) and
[root 404 page](../../www/404.html) are static site assets.

Run `just www::test-redirects` to test the mappings and error cases in
isolation. For HTTP verification, serve the built directory with a local
[Pages emulator](https://developers.cloudflare.com/pages/functions/local-development/).
For example, with Wrangler installed, run the following from the root.

```sh
wrangler pages dev tmp/www/site --ip 127.0.0.1 --port 8788
```

In another terminal, inspect the redirect, direct document and unknown term.

```sh
curl -sSI -H 'Accept: text/html' http://127.0.0.1:8788/ontology/capability/agent
curl -sSI -H 'Accept: text/turtle' http://127.0.0.1:8788/ontology/capability.ttl
curl -sSI http://127.0.0.1:8788/ontology/redcon/REDCON-99
```

Expect 303 to `/ontology/capability.ttl`, 200 with the Turtle media type
and 404 respectively. The root 404 page disables the default
[single-page fallback](https://developers.cloudflare.com/pages/configuration/serving-pages/).

## Cloudflare Pages

The current settings below publish the raw `www/` directory. Generated
guide and ontology URLs remain unavailable there until the
[integrated build](https://github.com/mparkachov/txing/issues/233) and
[Pages settings](https://github.com/mparkachov/txing/issues/234) take effect.

- Project: `txing-dev`
- Repository: `mparkachov/txing`
- Production branch: `main`
- Root directory: `www`
- Build command: `exit 0`
- Deploy command: leave empty
- Build output directory: `.`
- Domain: `txing.dev`
- Environment variables: none
- Build watch paths include: `www/*`
- Build watch paths exclude: empty

If Cloudflare is configured with the repository root as the Pages root instead,
set the build output directory to `www`. With the recommended `www` root
directory, use `.`.

Configure build watch paths in Cloudflare Pages under Settings > Build > Build
watch paths. Cloudflare documents this static-site setup in
[Static HTML](https://developers.cloudflare.com/pages/framework-guides/deploy-anything/),
folder-gated deploys in
[Build watch paths](https://developers.cloudflare.com/pages/configuration/build-watch-paths/),
and domain attachment in
[Custom domains](https://developers.cloudflare.com/pages/configuration/custom-domains/).
