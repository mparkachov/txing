# www subproject guide

## Scope
- This directory contains the public landing page and guide sources for
  `txing.dev`. [Build and preview](../docs/components/www.md#build-and-preview)
  from the repository root. `just www::build` replaces the disposable
  `dist/` tree. `just www::dev` builds and serves it with local Wrangler Pages.

## Rules
- Read `../docs/agent-guidance/editing-boundaries.md` before changing public-site
  hosting or Cloudflare behavior.
- Keep the landing page static. Author the [architecture guide](../docs/components/www.md#architecture-guide)
  in `guide/` with stock Zensical settings in `zensical.toml`. Use the existing
  logo and favicon, built-in theme and local search. Generate graphs with
  the stock ttl3d CLI. Keep public assets and chapters explicit in the
  [build script](../tools/www/pages.py). Keep drafts, build inputs and engineering
  guides out of `dist/`.
- Keep the six homepage links, chapter paths and graph links aligned.
  Link to the [graph pages](guide/ontology/index.md) from the guide.
  Each page embeds an unchanged ttl3d viewer and links to the same file
  for standalone viewing. Run `just www::test-guide www::test-maps` after changes.
- Keep ontology redirects generated from [RDF ownership](../docs/ontology-architecture.md#turtle-first-publication).
  Run `just www::test-redirects` after publication changes. Run
  `just www::test-http` in another terminal during the [Pages preview](../docs/components/www.md#verification)
  to verify redirects, headers, imports and 404s.
- Do not add Vite, package manager files, JavaScript build steps, runtime auth, Cognito callback handling, AWS credentials, or version metadata.
- The sign-in link should point to the office SPA sign-in entrypoint: `https://office.txing.dev/?signin=1`.
- Keep publishing static and Git-driven. Wrangler is for local preview only.
  The [Pages build](../docs/components/www.md#cloudflare-pages) runs
  `python tools/www/pages.py` from the repository root. Keep the build and
  file checks there, with dependencies pinned in `tools/www/requirements.txt`.
  The [Just recipes](../tools/just/www.just) are local entry points only.
- Run `just www::pages` after publication changes. Keep the emitted
  [watch paths](../docs/components/www.md#build-watch-paths) aligned with
  build inputs. Flag changes to the include list for the developer to apply
  in the dashboard. Leave live settings and publication to the developer.
