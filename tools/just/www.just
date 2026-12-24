set shell := ["sh", "-eu", "-c"]

root_dir := canonicalize(source_directory() / "../..")
export TMPDIR := root_dir / "tmp"
export UV_CACHE_DIR := TMPDIR / "uv-cache"
export UV_PYTHON_INSTALL_DIR := TMPDIR / "uv-python"
publish := "uv run --isolated --python 3.13 --with-requirements tools/www/requirements.txt"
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

# Render the full ontology and six standalone chapter graphs in tmp/www/maps.
maps:
    #!/bin/sh
    set -eu
    cd "{{ root_dir }}"
    out=tmp/www/maps
    inputs=tmp/www/graph-sources
    rm -rf "$out" "$inputs"
    mkdir -p "$out" "$inputs"
    # Resolve relative IRIs against the published documents, keeping local paths out of the viewer.
    for source in ontology/*.ttl; do
        { printf '@base <https://txing.dev/%s> .\n' "$source"; cat "$source"; } > "$inputs/${source##*/}"
    done
    set -- "$inputs"/*.ttl --type-links --view 3d --labels always
    {{ publish }} ttl3d "$@" --title 'Full txing ontology' -o "$out/full.html"

    set -- "$@" --hops 2
    {{ publish }} ttl3d "$@" --title 'What is a txing?' \
        --focus txing:Txing -o "$out/txing.html"

    # Only the Concept chapter draws schema relationships as edges.
    set -- "$@" --attribute-preds rdfs:domain,rdfs:range,rdfs:subClassOf,owl:disjointWith
    {{ publish }} ttl3d "$@" --title 'Sparkplug reports and availability' \
        --focus txing:MessageType,txing:Availability,txing:Lifecycle -o "$out/lifecycle.html"
    {{ publish }} ttl3d "$@" --title 'REDCON readiness levels' \
        --focus redcon:Level -o "$out/readiness.html"
    {{ publish }} ttl3d "$@" --title 'Capability kinds' \
        --focus txing:Capability -o "$out/capabilities.html"
    {{ publish }} ttl3d "$@" --title 'Evidence for the Agent indicator' \
        --focus capability:agent,capability:executionEligibility,capability:verifiedExecution -o "$out/agent.html"
    {{ publish }} ttl3d "$@" --title 'Office and Witness' \
        --focus txing:Office,txing:Witness -o "$out/office.html"

# Regenerate the maps and compare their contents with the domain modules.
test-maps: maps
    cd "{{ root_dir }}" && {{ publish }} python tools/www/test_maps.py

# Stage only the public guide chapters, branding and freshly generated maps.
guide: maps
    #!/bin/sh
    set -eu
    cd "{{ root_dir }}"
    stage=tmp/www/build
    rm -rf "$stage"
    mkdir -p "$stage/guide/assets" "$stage/guide/ontology"
    cp www/zensical.toml "$stage/"
    cp www/guide/index.md www/guide/concept.md www/guide/industry-standards.md \
        www/guide/military-readiness.md www/guide/software-stack.md \
        www/guide/distributed-ai.md www/guide/full-stack-coverage.md "$stage/guide/"
    for page in index full txing lifecycle readiness capabilities agent office; do
        cp "www/guide/ontology/$page.md" "$stage/guide/ontology/"
    done
    cp www/txing-logo.png www/favicon.ico "$stage/guide/assets/"
    cp -R tmp/www/maps "$stage/guide/"
    {{ publish }} zensical build --config-file "$stage/zensical.toml" --clean --strict

# Assemble the complete Pages output and replace dist only after all generators succeed.
build: guide
    #!/bin/sh
    set -eu
    cd "{{ root_dir }}"
    site=tmp/www/build/site
    cp www/index.html www/404.html www/_headers www/styles.css www/txing-theme.css \
        www/apple-touch-icon.png www/favicon.ico www/og-image.png www/txing-logo.png "$site/"
    {{ publish }} python -m tools.www.publish_ontology "$site"
    rm -rf dist
    mv "$site" dist

# Build once, run the file checks and list the Pages watch paths to include.
pages: test-redirects test-guide test-maps
    #!/bin/sh
    set -eu
    cd "{{ root_dir }}"
    printf '%s\n' 'Pages build watch paths (include)' \
        'www/*' 'ontology/*' 'tools/www/*' tools/just/www.just tools/ontology/vocabulary.py
    # The publisher checks the existence of every repository source behind a 302.
    awk '$3 == 302 {print substr($1, 2)}' dist/_redirects

# Check static ontology routing, source links and publication failures.
test-redirects:
    mkdir -p "{{ TMPDIR }}"
    cd "{{ root_dir }}" && {{ publish }} python -m tools.www.test_redirects

# Verify the generated guide, navigation, chapter resources and search index.
test-guide: build
    cd "{{ root_dir }}" && {{ publish }} python tools/www/test_guide.py

# Check responses on the local Pages preview in another terminal.
test-http:
    cd "{{ root_dir }}" && {{ publish }} python -m tools.www.check_http {{ preview_port }}
