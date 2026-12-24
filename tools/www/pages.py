"""Build the static site from the repository root, locally or on Cloudflare Pages."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
WORK = Path("tmp/www")
BIN = WORK / "venv/bin"
PYTHON = BIN / "python"
MAPS = WORK / "maps"
STAGE = WORK / "build"
DIST = Path("dist")
# The publisher checks GitHub redirect targets separately on each build.
WATCH_PATHS = ("www/*", "ontology/*", "tools/www/*", "tools/ontology/vocabulary.py")
HOME = (
    "index.html", "404.html", "_headers", "styles.css", "txing-theme.css",
    "apple-touch-icon.png", "favicon.ico", "og-image.png", "txing-logo.png",
)
CHAPTERS = (
    "index", "concept", "industry-standards", "military-readiness",
    "software-stack", "distributed-ai", "full-stack-coverage",
)
GRAPHS = {
    "full": ("Full txing ontology", None),
    "txing": ("What is a txing?", "txing:Txing"),
    "lifecycle": ("Sparkplug reports and availability", "txing:MessageType,txing:Availability,txing:Lifecycle"),
    "readiness": ("REDCON readiness levels", "redcon:Level"),
    "capabilities": ("Capability kinds", "txing:Capability"),
    "agent": (
        "Evidence for the Agent indicator",
        "capability:agent,capability:executionEligibility,capability:verifiedExecution",
    ),
    "office": ("Office and Witness", "txing:Office,txing:Witness"),
}


def run(*command):
    subprocess.run(command, check=True)


def prepare():
    WORK.mkdir(parents=True, exist_ok=True)
    os.environ["TMPDIR"] = str(ROOT / "tmp")
    if not PYTHON.is_file():
        run(sys.executable, "-m", "venv", BIN.parent)
    run(
        PYTHON, "-m", "pip", "install", "--quiet", "--disable-pip-version-check",
        "--cache-dir", "tmp/pip-cache", "--only-binary=:all:", "-r", "tools/www/requirements.txt",
    )


def clean(directory):
    if directory.exists():
        shutil.rmtree(directory)
    directory.mkdir()


def maps():
    inputs = WORK / "graph-sources"
    clean(inputs)
    clean(MAPS)
    # Give the viewer public base IRIs without changing the published Turtle.
    for source in sorted(Path("ontology").glob("*.ttl")):
        base = f"@base <https://txing.dev/{source}> .\n".encode()
        (inputs / source.name).write_bytes(base + source.read_bytes())

    sources = sorted(inputs.glob("*.ttl"))
    for name, (title, focus) in GRAPHS.items():
        options = ["--type-links", "--view", "3d", "--labels", "always"]
        if focus:
            options.extend(["--hops", "2", "--focus", focus])
        if name not in ("full", "txing"):
            options.extend(["--attribute-preds", "rdfs:domain,rdfs:range,rdfs:subClassOf,owl:disjointWith"])
        run(BIN / "ttl3d", *sources, *options, "--title", title, "-o", MAPS / f"{name}.html")


def guide():
    maps()
    clean(STAGE)
    target = STAGE / "guide"
    (target / "ontology").mkdir(parents=True)
    (target / "assets").mkdir()
    shutil.copyfile("www/zensical.toml", STAGE / "zensical.toml")
    for name in CHAPTERS:
        shutil.copyfile(f"www/guide/{name}.md", target / f"{name}.md")
    for name in ("index", *GRAPHS):
        shutil.copyfile(f"www/guide/ontology/{name}.md", target / f"ontology/{name}.md")
    for name in ("txing-logo.png", "favicon.ico"):
        shutil.copyfile(Path("www") / name, target / "assets" / name)
    shutil.copytree(MAPS, target / "maps")
    run(BIN / "zensical", "build", "--config-file", STAGE / "zensical.toml", "--clean", "--strict")


def build():
    guide()
    site = STAGE / "site"
    for name in HOME:
        shutil.copyfile(Path("www") / name, site / name)
    run(PYTHON, "-m", "tools.www.publish_ontology", site)
    if DIST.exists():
        shutil.rmtree(DIST)
    site.rename(DIST)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", nargs="?", default="pages", choices=(
        "pages", "build", "guide", "maps", "test-redirects", "test-guide", "test-maps", "test-http",
    ))
    parser.add_argument("--port", type=int, default=5174)
    args = parser.parse_args()
    os.chdir(ROOT)
    prepare()
    match args.target:
        case "pages":
            build()
            run(PYTHON, "-m", "unittest", "tools.www.test_redirects", "tools.www.test_guide", "tools.www.test_maps")
            print("Pages build watch paths (include)", *WATCH_PATHS, sep="\n")
        case "build":
            build()
        case "guide":
            guide()
        case "maps":
            maps()
        case "test-redirects":
            run(PYTHON, "-m", "tools.www.test_redirects")
        case "test-guide":
            build()
            run(PYTHON, "-m", "tools.www.test_guide")
        case "test-maps":
            maps()
            run(PYTHON, "-m", "tools.www.test_maps")
        case "test-http":
            run(PYTHON, "-m", "tools.www.check_http", str(args.port))


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        sys.exit(error.returncode)
