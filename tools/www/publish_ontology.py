"""Publish original Turtle documents and exact Cloudflare Pages redirects."""

import argparse
import re
import shutil
from pathlib import Path
from urllib.parse import urljoin, urlsplit

from rdflib import DCTERMS, Graph, RDF, RDFS, SH, URIRef

from tools.ontology.vocabulary import BASE, EXTERNAL, KINDS, Invalid, load


ONTOLOGY = urlsplit(BASE).path
SHAPES = BASE + "shapes/"
GITHUB = "https://github.com/mparkachov/txing/blob/main"
MAX_RULES = 2000
MAX_LENGTH = 1000


def exact_path(path):
    if not re.fullmatch(r"/[A-Za-z0-9._~/-]+", path) or {"", ".", ".."} & set(path[1:].split("/")):
        raise ValueError(f"{path}: expected an exact path without wildcards or placeholders")
    return path


def redirect_text(routes):
    """Keep the entire file in Pages' static rule set."""
    if len(routes) > MAX_RULES:
        raise ValueError(f"{len(routes)} redirects exceed the Pages limit of {MAX_RULES} static rules")
    lines = []
    for path, (destination, status) in sorted(routes.items()):
        line = f"{exact_path(path)} {destination} {status}"
        if len(line) > MAX_LENGTH:
            raise ValueError(f"{path}: redirect exceeds the Pages limit of {MAX_LENGTH} characters")
        lines.append(line + "\n")
    return "".join(lines)


def local_references(graph, root):
    # The loader resolves relative references against file: URIs. The browser
    # carries the original fragment when the redirect target omits it.
    for predicate in (DCTERMS.source, RDFS.seeAlso):
        for ref in graph.objects(None, predicate):
            if not isinstance(ref, URIRef) or not ref.startswith("file:"):
                continue
            source = Path.from_uri(ref.partition("#")[0])
            if not source.resolve().is_relative_to(root) or not source.is_file():
                raise ValueError(f"{ref}: expected a source file inside the repository")
            yield exact_path("/" + source.relative_to(root).as_posix())


def named_shapes(root, document):
    # Resolve relative shape IRIs just as a client loading the public document would.
    data = (root / document[1:]).read_bytes()
    try:
        graph = Graph().parse(data=data, format="turtle", publicID=urljoin(BASE, document))
    except Exception as error:
        raise ValueError(f"{document}: invalid Turtle: {error}") from error

    for term, kind in graph.subject_objects(RDF.type):
        if kind not in (SH.NodeShape, SH.PropertyShape):
            continue
        if not isinstance(term, URIRef) or not term.startswith(BASE):
            continue
        name = term.removeprefix(SHAPES)
        if not term.startswith(SHAPES) or not name or any(char in name for char in "/?#"):
            raise ValueError(f"{document}: declare {term} directly under {SHAPES}")
        yield urlsplit(term).path


def publish(root, site):
    root = root.resolve()
    graph, owners = load(root / "ontology")
    routes = {}
    documents = set()
    for term, filename in owners.items():
        if not isinstance(term, URIRef) or term in EXTERNAL:
            continue
        if len(KINDS.intersection(graph.objects(term, RDF.type))) != 1:
            raise ValueError(f"{filename}: {term} requires one public declaration")
        document = ONTOLOGY + filename
        documents.add(document)
        routes[urlsplit(term).path] = (document, 303)

    for path in local_references(graph, root):
        if path in documents:
            continue
        if path.startswith(ONTOLOGY):
            if not path.startswith(ONTOLOGY + "shapes/") or not path.endswith(".ttl"):
                raise ValueError(f"{path}: unsupported ontology publication target")
            documents.add(path)
            for shape in named_shapes(root, path):
                if shape in routes:
                    raise ValueError(f"{path}: {shape} already declared in {routes[shape][0]}")
                routes[shape] = (path, 303)
        else:
            routes[path] = (GITHUB + path, 302)

    redirects = redirect_text(routes)
    for path in routes:
        target = site / path[1:]
        if path in documents or target.is_file() or (target / "index.html").is_file():
            raise ValueError(f"{path}: redirect would mask a published document")

    for path in sorted(documents):
        target = site / path[1:]
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(root / path[1:], target)
    (site / "_redirects").write_text(redirects, encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("site", type=Path, help="static site output directory")
    args = parser.parse_args()
    try:
        publish(Path.cwd(), args.site)
    except (Invalid, OSError, ValueError) as error:
        parser.error(str(error))
