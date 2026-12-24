set shell := ["sh", "-eu", "-c"]

root_dir := canonicalize(source_directory() / "../..")
www_dir := root_dir / "www"
export TMPDIR := root_dir / "tmp"
export UV_CACHE_DIR := TMPDIR / "uv-cache"
export UV_PYTHON_INSTALL_DIR := TMPDIR / "uv-python"
publish := "uv run --isolated --python 3.13 --with-requirements tools/www/requirements.txt"

dev:
    cd "{{ www_dir }}" && python3 -m http.server

# Render the six standalone chapter graphs in tmp/www/maps.
maps:
    #!/bin/sh
    set -eu
    cd "{{ root_dir }}"
    out=tmp/www/maps
    mkdir -p "$out"
    set -- ontology/*.ttl --hops 1 --type-links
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

# Preview the guide at /docs/ alongside the homepage and original Turtle files.
guide: maps
    #!/bin/sh
    set -eu
    cd "{{ root_dir }}"
    stage=tmp/www
    site="$stage/site"
    rm -rf "$stage/guide" "$site"
    mkdir -p "$stage/guide/assets" "$stage/guide/maps" "$site"
    cp www/zensical.toml "$stage/"
    cp www/guide/*.md "$stage/guide/"
    cp www/txing-logo.png www/favicon.ico "$stage/guide/assets/"
    cp "$stage"/maps/*.html "$stage/guide/maps/"
    cp www/index.html www/404.html www/_headers www/*.css www/*.png www/favicon.ico "$site/"
    {{ publish }} zensical build --config-file "$stage/zensical.toml" --clean --strict
    {{ publish }} python -m tools.www.publish_ontology "$site"

# Check static ontology routing, source links and publication failures.
test-redirects:
    mkdir -p "{{ TMPDIR }}"
    cd "{{ root_dir }}" && {{ publish }} python -m tools.www.test_redirects

# Verify the generated guide, navigation, chapter resources and search index.
test-guide: guide
    cd "{{ root_dir }}" && {{ publish }} python tools/www/test_guide.py
