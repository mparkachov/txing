set shell := ["sh", "-eu", "-c"]

root_dir := canonicalize(source_directory() / "../..")
export TMPDIR := root_dir / "tmp"
export UV_CACHE_DIR := TMPDIR / "uv-cache"
export UV_PYTHON_INSTALL_DIR := TMPDIR / "uv-python"
publish := "uv run --python 3.13 tools/www/pages.py"
preview_port := "5174"

# Build and preview the static site with local Pages routing.
dev: build
    #!/bin/sh
    set -eu
    mkdir -p "$TMPDIR/www/pages"
    cd "$TMPDIR/www/pages"
    export npm_config_cache="$TMPDIR/npm-cache"
    export WRANGLER_SEND_METRICS=false WRANGLER_LOG_PATH="$PWD/logs/"
    exec npx --yes wrangler@4.177.0 pages dev "{{ root_dir }}/dist" \
        --ip 127.0.0.1 --port {{ preview_port }} --compatibility-date 2026-01-01

# Build the same site, run the same checks and print the same watch paths as Cloudflare.
pages:
    cd "{{ root_dir }}" && {{ publish }}

# Assemble the static site without running the publication checks.
build:
    cd "{{ root_dir }}" && {{ publish }} build

# Stage the public guide, branding and graphs, then build with Zensical.
guide:
    cd "{{ root_dir }}" && {{ publish }} guide

# Render all seven standalone graphs in tmp/www/maps.
maps:
    cd "{{ root_dir }}" && {{ publish }} maps

# Check static ontology routing, source links and publication failures.
test-redirects:
    cd "{{ root_dir }}" && {{ publish }} test-redirects

# Verify the generated guide, navigation, chapter resources and search index.
test-guide:
    cd "{{ root_dir }}" && {{ publish }} test-guide

# Regenerate the maps and compare their contents with the domain modules.
test-maps:
    cd "{{ root_dir }}" && {{ publish }} test-maps

# Check responses on the local Pages preview in another terminal.
test-http:
    cd "{{ root_dir }}" && {{ publish }} test-http --port {{ preview_port }}
