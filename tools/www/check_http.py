"""Exercise the local Pages preview without following external redirects."""

import sys
import unittest
from http.client import HTTPConnection
from pathlib import Path

from rdflib import Graph, OWL


SITE = Path("dist")
ACCEPT = ("text/html", "text/turtle")


class Pages(unittest.TestCase):
    def setUp(self):
        self.client = HTTPConnection("127.0.0.1", self.port, timeout=10)
        self.addCleanup(self.client.close)

    def get(self, path, status=200, accept="text/html"):
        self.client.request("GET", path, headers={"Accept": accept})
        response = self.client.getresponse()
        body = response.read()
        self.assertEqual(response.status, status, f"GET {path} (Accept {accept})")
        return response.headers, body

    def test_static_site(self):
        # Pages serves directory indexes and normalizes standalone HTML links.
        for file in SITE.rglob("*"):
            if not file.is_file() or file.name in {"_headers", "_redirects", "404.html"}:
                continue
            path = "/" + file.relative_to(SITE).as_posix()
            with self.subTest(path=path):
                if file.name == "index.html":
                    path = path.removesuffix("index.html")
                elif file.suffix == ".html":
                    headers, _ = self.get(path, 308)
                    path = path.removesuffix(".html")
                    self.assertEqual(headers["Location"], path)
                _, body = self.get(path)
                self.assertTrue(body == file.read_bytes(), path)

    def test_exact_redirects(self):
        rules = (SITE / "_redirects").read_text().splitlines()
        self.assertIn("/ontology /ontology/txing.ttl 303", rules)
        self.assertIn("/ontology/Capability /ontology/txing.ttl 303", rules)
        self.assertIn("/ontology/capability /ontology/capability.ttl 303", rules)
        self.assertIn("/ontology/shapes/CapabilityBinding /ontology/shapes/capability.ttl 303", rules)
        for rule in rules:
            path, destination, status = rule.split()
            for accept in ACCEPT:
                with self.subTest(path=path, accept=accept):
                    headers, _ = self.get(path, int(status), accept)
                    self.assertEqual(headers["Location"], destination)

    def test_turtle_and_relative_imports(self):
        origin = f"http://127.0.0.1:{self.port}/"
        modules = set(Path("ontology").glob("*.ttl"))
        entry = Path("ontology/txing.ttl")
        shapes = {path.relative_to(SITE) for path in (SITE / "ontology/shapes").glob("*.ttl")}
        self.assertIn(Path("ontology/shapes/capability.ttl"), shapes)
        for file in modules | shapes:
            for accept in ACCEPT:
                with self.subTest(file=file, accept=accept):
                    headers, body = self.get("/" + file.as_posix(), accept=accept)
                    self.assertEqual(headers["Content-Type"], "text/turtle; charset=utf-8")
                    self.assertTrue(body == file.read_bytes(), str(file))
                    graph = Graph().parse(data=body, format="turtle", publicID=origin + file.as_posix())
                    if file == entry:
                        self.assertEqual(
                            set(map(str, graph.objects(None, OWL.imports))),
                            {origin + path.as_posix() for path in modules - {entry}},
                        )

    def test_unknown_paths(self):
        for path in (
            "/ontology/", "/ontology/CAPABILITY", "/ontology/redcon/REDCON-99",
            "/ontology/shapes/capabilitybinding", "/ontology/shapes/Level", "/ontology/shapes/vocabulary.ttl",
            "/ontology/missing.ttl", "/ontology/tests/cases/managed.ttl",
            "/AGENTS.md", "/docs/missing/", "/docs/guide/index.md",
        ):
            expected = SITE / ("docs/404.html" if path.startswith("/docs/") else "404.html")
            for accept in ACCEPT:
                with self.subTest(path=path, accept=accept):
                    _, body = self.get(path, 404, accept)
                    self.assertTrue(body == expected.read_bytes(), path)


if __name__ == "__main__":
    Pages.port = int(sys.argv.pop(1))
    if not (SITE / "_redirects").is_file():
        sys.exit("Missing dist/_redirects. Start just www::dev in another terminal first.")
    unittest.main(failfast=True)
