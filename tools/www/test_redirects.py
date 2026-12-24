"""Verify the Pages publication against the Turtle actually served to clients."""

import shutil
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from urllib.parse import urlsplit

from rdflib import DCTERMS, Graph, OWL, RDF, RDFS, SH, URIRef

from tools.ontology.vocabulary import KINDS, Invalid
from tools.www.pages import WATCH_PATHS
from tools.www.publish_ontology import publish, redirect_text


ROOT = Path.cwd()
ORIGIN = "https://txing.dev"


class Publication(unittest.TestCase):
    def setUp(self):
        scratch = TemporaryDirectory(dir=ROOT / "tmp")
        self.addCleanup(scratch.cleanup)
        self.site = Path(scratch.name) / "site"

    def routes(self):
        lines = (self.site / "_redirects").read_text().splitlines()
        routes = {path: (dest, code) for path, dest, code in map(str.split, lines)}
        self.assertEqual(len(routes), len(lines))
        return routes

    def test_every_public_declaration_and_import(self):
        publish(ROOT, self.site)
        expected = {}
        documents = {}
        sources = set()
        for source in (ROOT / "ontology").glob("*.ttl"):
            path = "/ontology/" + source.name
            data = (self.site / path[1:]).read_bytes()
            self.assertTrue(data == source.read_bytes(), path)
            graph = Graph().parse(data=data, format="turtle", publicID=ORIGIN + path)
            documents[path] = graph
            for predicate in (DCTERMS.source, RDFS.seeAlso):
                for ref in graph.objects(None, predicate):
                    if str(ref).startswith(ORIGIN + "/") and not str(ref).startswith(ORIGIN + "/ontology/"):
                        sources.add(urlsplit(ref).path)
            for subject, kind in graph.subject_objects(RDF.type):
                if kind in KINDS and str(subject).startswith(ORIGIN + "/ontology"):
                    expected[str(subject).removeprefix(ORIGIN)] = (path, "303")

        for source in (self.site / "ontology/shapes").glob("*.ttl"):
            path = "/" + source.relative_to(self.site).as_posix()
            graph = Graph().parse(data=source.read_bytes(), format="turtle", publicID=ORIGIN + path)
            for kind in (SH.NodeShape, SH.PropertyShape):
                for term in graph.subjects(RDF.type, kind):
                    if isinstance(term, URIRef) and term.startswith(ORIGIN + "/ontology/shapes/"):
                        expected[term.removeprefix(ORIGIN)] = (path, "303")

        routes = self.routes()
        for path in sources:
            expected[path] = ("https://github.com/mparkachov/txing/blob/main" + path, "302")
        self.assertEqual(routes, expected)
        self.assertEqual(routes["/ontology"], ("/ontology/txing.ttl", "303"))
        self.assertEqual(routes["/ontology/Capability"], routes["/ontology"])
        self.assertEqual(routes["/ontology/capability"], ("/ontology/capability.ttl", "303"))
        self.assertEqual(routes["/ontology/redcon/DCMD.redcon"], ("/ontology/redcon.ttl", "303"))
        self.assertNotIn("/ontology/redcon/REDCON-99", routes)
        self.assertTrue(routes.keys().isdisjoint(documents))
        imports = documents["/ontology/txing.ttl"].objects(URIRef(ORIGIN + "/ontology"), OWL.imports)
        self.assertEqual(set(map(str, imports)), {ORIGIN + p for p in documents if p != "/ontology/txing.ttl"})

    def test_pages_watch_paths(self):
        publish(ROOT, self.site)
        self.assertEqual(self.routes()["/README.md"][1], "302")
        self.assertCountEqual(
            WATCH_PATHS,
            ("www/*", "ontology/*", "tools/www/*", "tools/ontology/vocabulary.py"),
        )

    def test_referenced_shape_only(self):
        publish(ROOT, self.site)
        shape = "ontology/shapes/capability.ttl"
        self.assertEqual((self.site / shape).read_bytes(), (ROOT / shape).read_bytes())
        routes = self.routes()
        self.assertEqual(routes["/ontology/shapes/CapabilityBinding"], ("/" + shape, "303"))
        self.assertNotIn("/" + shape, routes)
        self.assertNotIn("/ontology/shapes/Level", routes)
        self.assertFalse((self.site / "ontology/shapes/vocabulary.ttl").exists())
        self.assertFalse((self.site / "ontology/tests").exists())

    def test_guide_collisions(self):
        shadowed = self.site / "docs/sparkplug-lifecycle.md"
        shadowed.parent.mkdir(parents=True)
        shadowed.touch()
        with self.assertRaisesRegex(ValueError, "sparkplug-lifecycle.md"):
            publish(ROOT, self.site)
        self.assertFalse((self.site / "_redirects").exists())

    def source_tree(self):
        # Use a private source tree so even failed tests leave the checkout untouched.
        root = self.site.parent / "repo"
        publish(ROOT, self.site)
        shutil.copytree(self.site / "ontology", root / "ontology")
        for path, (_, code) in self.routes().items():
            if code == "302":
                target = root / path[1:]
                target.parent.mkdir(parents=True, exist_ok=True)
                target.touch()
        return root

    def test_term_changes(self):
        root = self.source_tree()
        original = (self.site / "_redirects").read_bytes()
        module = root / "ontology/txing.ttl"
        text = module.read_text()
        module.write_text(text + """
txing:NewTerm a owl:Class ;
    skos:prefLabel "New"@en ;
    skos:definition "A test term."@en .
""")
        publish(root, self.site)
        self.assertEqual(self.routes()["/ontology/NewTerm"], ("/ontology/txing.ttl", "303"))
        module.write_text(text)
        publish(root, self.site)
        self.assertEqual((self.site / "_redirects").read_bytes(), original)

    def test_named_shapes_follow_their_document(self):
        root = self.source_tree()
        original = self.routes()
        module = root / "ontology/txing.ttl"
        text = module.read_text()
        extra = root / "ontology/shapes/extra.ttl"
        extra.write_text("""
@prefix sh: <http://www.w3.org/ns/shacl#> .
<Example> a sh:NodeShape ; sh:property <ExampleName>, [ sh:path sh:name ] .
<ExampleName> a sh:PropertyShape ; sh:path sh:name .
<https://example.org/Foreign> a sh:NodeShape .
""")
        module.write_text(text + "\ntxing:Txing rdfs:seeAlso <shapes/extra.ttl> .\n")
        publish(root, self.site)
        self.assertEqual(self.routes(), original | {
            "/ontology/shapes/Example": ("/ontology/shapes/extra.ttl", "303"),
            "/ontology/shapes/ExampleName": ("/ontology/shapes/extra.ttl", "303"),
        })
        module.write_text(text)
        publish(root, self.site)
        self.assertEqual(self.routes(), original)

    def test_invalid_shape_publication(self):
        root = self.source_tree()
        module = root / "ontology/txing.ttl"
        module.write_text(module.read_text() + "\ntxing:Txing rdfs:seeAlso <shapes/extra.ttl> .\n")
        extra = root / "ontology/shapes/extra.ttl"
        for declaration, error in (
            ("<CapabilityBinding> a sh:NodeShape .", "CapabilityBinding"),
            ("<capability.ttl> a sh:NodeShape .", "mask a published document"),
            ("<Example#part> a sh:NodeShape .", "Example#part"),
            ("<Example?part> a sh:NodeShape .", "Example\\?part"),
            ("<../Capability> a sh:NodeShape .", "Capability"),
            ("<Broken> a", "extra.ttl"),
        ):
            with self.subTest(declaration=declaration):
                extra.write_text("@prefix sh: <http://www.w3.org/ns/shacl#> .\n" + declaration)
                with self.assertRaisesRegex(ValueError, error):
                    publish(root, self.site)

    def test_invalid_publication(self):
        root = self.source_tree()
        module = root / "ontology/txing.ttl"
        text = module.read_text()
        for declaration, error in (
            ("redcon:Level a owl:Class", "ownership"),
            ("txing:txing.ttl a owl:Class", "txing.ttl"),
            ("txing:MissingType skos:prefLabel \"No declaration\"@en", "MissingType"),
            ("txing:Txing rdfs:seeAlso <../docs/missing.md>", "missing.md"),
            ("txing:Txing rdfs:seeAlso <shapes/missing.ttl>", "missing.ttl"),
        ):
            with self.subTest(declaration=declaration):
                module.write_text(text + f"\n{declaration} .\n")
                with self.assertRaisesRegex((ValueError, Invalid), error):
                    publish(root, self.site)
        module.write_text(text)
        (root / "ontology/aws.ttl").unlink()
        with self.assertRaisesRegex(Invalid, "aws.ttl"):
            publish(root, self.site)

    def test_pages_rule_limits(self):
        routes = {f"/ontology/T{i}": ("/ontology/txing.ttl", 303) for i in range(2000)}
        self.assertEqual(len(redirect_text(routes).splitlines()), 2000)
        routes["/ontology/Overflow"] = ("/ontology/txing.ttl", 303)
        with self.assertRaisesRegex(ValueError, "2000"):
            redirect_text(routes)
        with self.assertRaisesRegex(ValueError, "1000"):
            redirect_text({"/ontology/" + "a" * 1000: ("/ontology/txing.ttl", 303)})
        with self.assertRaisesRegex(ValueError, "wildcard"):
            redirect_text({"/ontology/*": ("/ontology/txing.ttl", 303)})


if __name__ == "__main__":
    unittest.main()
