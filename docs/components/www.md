# Public WWW

The public site serves static content for `txing.dev`. Office handles
authentication. The public site has no Cognito callbacks or AWS credentials.

## Current Scope

- handwritten `txing.dev` landing page with links to the six guide chapters
- searchable architecture guide, ontology reference and interactive graphs under `/docs/`
- machine-readable Turtle documents and exact redirects under `/ontology`
- sign-in link to the office SPA
- Cloudflare Pages Git publishing
- no Vite project, frontend package manager or site version field

The sign-in link points to `https://office.txing.dev/?signin=1`. The office SPA
then starts the PKCE Cognito flow from the office origin, so Cognito returns to
`https://office.txing.dev/`.

## Build and preview

Run these commands from the repository root. The [local recipes](../../tools/just/www.just)
use uv to select Python 3.13 and run the same [build script](../../tools/www/pages.py)
as Cloudflare Pages. The script creates a virtual environment in
`tmp/www/venv/` and uses pip to install the [pinned publishing packages](../../tools/www/requirements.txt),
including Zensical and ttl3d. The first build needs network access. The site
build is independent of Office and the Python 3.15+ ontology validation environment.

```sh
just www::build
```

The script generates the graphs, stages the listed Markdown chapters and
brand assets under `tmp/www/`, then runs a strict Zensical build. It adds
the public landing page files and publishes the ontology against that
complete tree. A successful build replaces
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

Run the complete Pages build locally to generate the site once, run all
three file test suites and print the dashboard watch paths.

```sh
just www::pages
```

For focused checks, use `just www::test-redirects` for publication rules
and source links, `just www::test-guide` for the published files, navigation
and search index, or `just www::test-maps` for graph data and selections.

For HTTP checks, keep `just www::dev` running and use another terminal.

```sh
just www::test-http
```

This compares served assets with `dist/`, including nested chapters, the
search worker and index, and all seven graphs after Pages normalizes their
`.html` links. It checks every generated redirect with HTML and Turtle
`Accept` headers, verifies the original Turtle bytes, media type and relative
imports, and checks both root and guide 404 pages. It inspects GitHub
redirect destinations locally. A plain file server ignores `_redirects` and
`_headers` and cannot verify these behaviors.

## Architecture guide

The two top-level sections use Zensical's [navigation tabs](https://zensical.org/docs/setup/navigation/#navigation-tabs)
on wide screens and its navigation drawer on smaller screens. **Architecture**
starts at `/docs/`. **[Ontology](../../www/guide/ontology/index.md)** at
`/docs/ontology/` brings together the full graph, six focused chapter graphs,
Turtle modules and validation shape. Keep the public IRIs under `/ontology` reserved for
machine-readable publication.

The [guide](../../www/guide/index.md) explains the pattern to developers
using the reference implementation. Keep the chapter order and URLs aligned
with the [homepage](../../www/index.html) and [Zensical navigation](../../www/zensical.toml).
Link to the owning engineering guides and contracts on GitHub for implementation
details and procedures.

Stock Zensical provides local search and the slate and cyan palette.
The guide logo returns to the homepage. Each graph link leads to a page
under `/docs/ontology/` that embeds the corresponding [ttl3d viewer](../ontology-architecture.md#ontology-visualization)
from `/docs/maps/`. The Ontology menu beside the viewer lets readers
switch graphs or return to **Overview**. On narrow screens, open the
navigation drawer to reach the same menu. **Open full screen** opens the
standalone viewer in a new tab. The seven graph pages hide the right
sidebar and stay out of search results so readers
find the explanations in the overview and chapters. Keep drafts outside
the build script's list of published pages and keep engineering guides on GitHub.

The [Full-stack coverage](../../www/guide/full-stack-coverage.md) sequence
diagram uses a Mermaid fence. Zensical loads Mermaid from `unpkg.com` in the
browser. Keep the diagram source inside `data-search-exclude` so local search
returns the surrounding explanation. Check that the diagram renders in the
Pages preview and that the written steps also work on their own.

## Ontology publication

The [Turtle-first publisher](../ontology-architecture.md#turtle-first-publication)
reads the ontology declarations and named SHACL shapes in linked files
after the guide build so it can detect collisions with existing URLs.
Keep `dist/_redirects` generated.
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

The Git-connected **txing-dev** project publishes the homepage, guide and
ontology together from `dist/`. The developer controls the dashboard and
Git rollout.

### Dashboard settings

In Workers & Pages → txing-dev → Settings, apply the following
[build configuration](https://developers.cloudflare.com/pages/configuration/build-configuration/).
Keep Office in its own project. This site needs no Pages Functions, runtime
credentials or additional domain.

| Setting | Value |
|---|---|
| Repository | `mparkachov/txing` |
| Production branch | `main` |
| Custom domain | Keep `txing.dev` attached |
| Build system version | Version 3 |
| Framework preset | None |
| Root directory | Leave blank for the repository root |
| Build output directory | `dist` |
| Deploy command | Leave empty |
| Build variables for Production and Preview | Set `SKIP_DEPENDENCY_INSTALL=1` and leave `PYTHON_VERSION` unset |

Use this **Build command**.

```sh
python tools/www/pages.py
```

Use the Python interpreter preinstalled on the [Pages build image](https://developers.cloudflare.com/pages/configuration/build-image/).
Remove any existing `PYTHON_VERSION` override from both environments.
This avoids compiling a specific Python release during setup and lets
Cloudflare update the interpreter with the image.

`SKIP_DEPENDENCY_INSTALL=1` leaves package installation to the build script.
It installs the pinned dependencies with pip and runs the same checks as
`just www::pages`. Pages requires neither Just nor uv. Any failed install,
generator or check returns a nonzero status, which prevents Pages from
uploading the output.

### Build watch paths

Run `just www::pages` locally. In **Settings → Build → Build watch paths**,
replace the default `*` or the old `www/*` rule with **every line below
`Pages build watch paths (include)`** in the successful build output.
Enter each path separately and leave excludes empty.

The four entries cover the site, ontology, publishing tools and shared
vocabulary parser.

```text
www/*
ontology/*
tools/www/*
tools/ontology/vocabulary.py
```

Editing a file linked through a GitHub redirect leaves the generated site
unchanged. The publisher still checks that each target exists on every build.
If you rename or delete a referenced file outside these paths, update the
Turtle reference in the same change. Otherwise the next site build will
detect the missing target.

The [watch path rules](https://developers.cloudflare.com/pages/configuration/build-watch-paths/)
match nested files and can bypass filtering for empty or large pushes.

### Preview and rollout

1. Apply the settings to the existing project. Check that [branch controls](https://developers.cloudflare.com/pages/configuration/branch-build-controls/)
   permit a preview from the intended non-production branch. Push the
   candidate there when ready. Use the commit-specific URL from
   [Preview deployments](https://developers.cloudflare.com/pages/configuration/preview-deployments/).
2. Verify the build log shows passing checks and compare the reported
   watch paths with the dashboard. Open `/` and check Documentation, all
   six chapter cards and the Office sign-in destination. Reload
   `/docs/military-readiness/` directly. Search for `DCMD`,
   `capability.agent` and `Ember Watch`. Open the full graph from Ontology,
   switch between 3D and 2D and inspect a node. Check **Open full screen**.
   Use the Ontology menu to switch graphs and return to **Overview**.
   Follow each chapter's graph,
   Turtle and GitHub links. Check that the guide logo returns home.
3. Perform the HTTP checks below on the same preview. When satisfied,
   merge or push the reviewed changes to `main` through the usual Git
   workflow. Confirm the production deployment succeeded and repeat the
   checks on `https://txing.dev`. Local commands never deploy.

### Hosted HTTP checks

Run from the repository root at the reviewed commit. Set `site` to the
preview origin without a trailing slash. Check the first response for
each route, then follow the entry redirect and compare the published files
with the checkout. A successful `cmp` prints nothing.

```sh
site='https://<deployment>.<project>.pages.dev'
for route in /ontology /ontology/Capability /ontology/capability \
    /ontology/capability/agent /ontology/shapes/CapabilityBinding \
    /README.md /ontology/CAPABILITY /ontology/shapes/capabilitybinding \
    /ontology/missing.ttl /docs/missing/; do
    printf '\n%s\n' "$route"
    curl -sSI -H 'Accept: text/html' "$site$route"
done
curl -fsSL -H 'Accept: text/turtle' -D - "$site/ontology"
for name in txing aws capability lifecycle redcon shapes/capability; do
    curl -fsSI "$site/ontology/$name.ttl"
    curl -fsS "$site/ontology/$name.ttl" | cmp - "ontology/$name.ttl"
done
```

| Request | Expected result |
|---|---|
| `/ontology`, `/ontology/Capability` | 303 to `/ontology/txing.ttl` |
| `/ontology/capability`, `/ontology/capability/agent` | 303 to `/ontology/capability.ttl` |
| `/ontology/shapes/CapabilityBinding` | 303 to `/ontology/shapes/capability.ttl` |
| `/README.md` | 302 to the repository's `blob/main/README.md` on GitHub |
| Wrong case, missing Turtle or missing guide page | 404 with the appropriate root or guide error page |
| Entry document after following the 303 | Original Turtle with relative imports of `aws.ttl`, `capability.ttl`, `lifecycle.ttl` and `redcon.ttl` |
| All five documents and the separately referenced capability shape | 200 with `Content-Type: text/turtle; charset=utf-8` |

Check the status before parsing Turtle. The wildcard header rule can
also apply to a 404 response for a missing `.ttl` file.
