# www subproject guide

## Scope
- This directory contains the public static `txing.dev` web site.

## Rules
- Read `../docs/agent-guidance/editing-boundaries.md` before changing public-site
  hosting or Cloudflare behavior.
- Keep the landing page static. Author the [architecture guide](../docs/components/www.md#architecture-guide)
  in `guide/` with stock Zensical settings in `zensical.toml`. Use the existing
  logo and favicon, built-in theme and local search. Keep generated output
  outside `www/`.
- Keep the six homepage links, chapter paths and graph links aligned. Run
  `just www::test-guide` from the repository root after changing them.
- Do not add Vite, package manager files, JavaScript build steps, runtime auth, Cognito callback handling, AWS credentials, or version metadata.
- The sign-in link should point to the office SPA sign-in entrypoint: `https://office.txing.dev/?signin=1`.
- Cloudflare Pages should deploy this site only when `www/*` changes.
