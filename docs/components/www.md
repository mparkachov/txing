# Public WWW

The public site serves static content for `txing.dev`. Office handles
authentication. The public site has no Cognito callbacks or AWS credentials.

## Current Scope

- handwritten `txing.dev` landing page with links to the six guide chapters
- searchable architecture guide and six interactive graphs under `/docs/`
- machine-readable Turtle documents and exact redirects under `/ontology`
- sign-in link to the office SPA
- Cloudflare Pages Git publishing
- no Vite project, frontend package manager or site version field

The sign-in link points to `https://office.txing.dev/?signin=1`. The office SPA
then starts the PKCE Cognito flow from the office origin, so Cognito returns to
`https://office.txing.dev/`.

## Build and preview

Run these commands from the repository root. The static build needs Just
and uv. On first use, uv can download Python 3.13 and the
[pinned publishing packages](../../tools/www/requirements.txt), including
Zensical 0.1.7 and ttl3d 0.9.3. The 3.13 series includes the
[Pages v3 baseline](https://developers.cloudflare.com/pages/configuration/build-image/)
of 3.13.3. The build uses its own environment, independent of Office and
the Python 3.15+ ontology validation environment.

```sh
just www::build
```

The [recipes](../../tools/just/www.just) generate the six maps, stage the
listed Markdown chapters and brand assets under `tmp/www/`, then run a
strict Zensical build. They add the public landing page files and publish
the ontology against that complete tree. A successful build replaces
**all of `dist/`** at the repository root. Keep both generated directories
disposable. Only `dist/` is the Pages publication directory.

For local review, also install Node.js 22.19.0 or newer with npm. The
following command builds the site and starts [Wrangler Pages](https://developers.cloudflare.com/pages/functions/local-development/)
on loopback. npx fetches the pinned Wrangler CLI on first use. Node.js is
only needed for this emulator.

```sh
just www::dev
```

Open [the homepage](http://127.0.0.1:5174/) or [the guide](http://127.0.0.1:5174/docs/).
Follow a chapter into its graph and Turtle source, then try local search
for `DCMD`, `capability.agent` or `Ember Watch`. Restart `just www::dev`
after source edits to rebuild and reload routing rules.

### Verification

For file checks, run the three suites together. They rebuild once and
check the publication boundary, graph data, navigation, canonical URLs,
search index, source links and redirect generation, including failure cases.

```sh
just www::test-redirects www::test-guide www::test-maps
```

For HTTP checks, keep `just www::dev` running and use another terminal.

```sh
just www::test-http
```

This compares served assets with `dist/`, including nested chapters, the
search worker and index, and the six graphs after Pages normalizes their
`.html` links. It checks every generated redirect with HTML and Turtle
`Accept` headers, verifies the original Turtle bytes, media type and relative
imports, and checks both root and guide 404 pages. It inspects GitHub
redirect destinations locally. A plain file server ignores `_redirects` and
`_headers` and cannot verify these behaviors.

## Architecture guide

The [guide](../../www/guide/index.md) explains the pattern to developers
using the reference implementation. Keep the chapter order and URLs aligned
with the [homepage](../../www/index.html) and [Zensical navigation](../../www/zensical.toml).
Link to the owning engineering guides and contracts on GitHub for implementation
details and procedures.

Stock Zensical provides local search and the slate and cyan palette.
The guide logo returns to the homepage. The [six graphs](../ontology-architecture.md#ontology-visualization)
come directly from the ttl3d CLI. Keep drafts outside the recipe's list of
published chapters and keep the original engineering guides on GitHub.

## Ontology publication

The [Turtle-first publisher](../ontology-architecture.md#turtle-first-publication)
reads the current ontology declarations after the guide build so it can
detect collisions with existing URLs. Keep `dist/_redirects` generated.
The [Turtle header](../../www/_headers) and
[root 404 page](../../www/404.html) are static site assets.

To inspect individual responses during the [local preview](#build-and-preview),
request a term, a direct document and an unknown term.

```sh
curl -sSI -H 'Accept: text/html' http://127.0.0.1:5174/ontology/capability/agent
curl -sSI -H 'Accept: text/turtle' http://127.0.0.1:5174/ontology/capability.ttl
curl -sSI http://127.0.0.1:5174/ontology/redcon/REDCON-99
```

Expect 303 to `/ontology/capability.ttl`, 200 with the Turtle media type
and 404 respectively. The root 404 page disables the default
[single-page fallback](https://developers.cloudflare.com/pages/configuration/serving-pages/).

## Cloudflare Pages

The current settings below publish the raw `www/` directory. The generated
guide and ontology URLs remain unavailable on the public site until the
[Pages settings](https://github.com/mparkachov/txing/issues/234) switch
the Git build to `dist/`. The local preview performs no deployment.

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
