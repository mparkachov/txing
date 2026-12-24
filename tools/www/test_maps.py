"""Check the graph data embedded by the pinned ttl3d CLI, independent of layout."""

import json
import unittest
from pathlib import Path

from rdflib import Graph, OWL, RDF, SKOS, URIRef


MAPS = Path("tmp/www/maps")
BASE = "https://txing.dev/ontology/"
FOCUS = {
    "txing": {"Txing"},
    "lifecycle": {"MessageType", "Availability", "Lifecycle"},
    "readiness": {"redcon/Level"},
    "capabilities": {"Capability"},
    "agent": {"capability/agent", "capability/executionEligibility", "capability/verifiedExecution"},
    "office": {"Office", "Witness"},
}
SCHEMA = {"domain", "range", "subClassOf", "disjointWith"}


class OntologyMaps(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = Graph()
        for path in Path("ontology").glob("*.ttl"):
            cls.source.parse(path)
        cls.terms = {
            str(term) for term in cls.source.subjects(SKOS.prefLabel)
            if str(term).startswith(BASE) and (term, RDF.type, OWL.Ontology) not in cls.source
        }

    def read_map(self, chapter):
        html = (MAPS / f"{chapter}.html").read_text(encoding="utf-8")
        self.assertFalse("<script src=" in html or "file://" in html, chapter)
        data, _ = json.JSONDecoder().raw_decode(html.split("const DATA = ", 1)[1])
        nodes = {node["id"]: node for node in data["nodes"]}
        # ttl3d combines both directions of an edge in one record.
        edges = set()
        for link in data["links"]:
            a, b = link["source"], link["target"]
            edges.update((a, p, b) for p in link["predicates"])
            edges.update((b, p, a) for p in link["reverse"])
        return nodes, edges

    def test_viewer_defaults(self):
        for graph in ("full", *FOCUS):
            with self.subTest(graph=graph):
                html = (MAPS / f"{graph}.html").read_text(encoding="utf-8")
                config, _ = json.JSONDecoder().raw_decode(html.split("const CONFIG = ", 1)[1])
                self.assertEqual(config["view"], "3d")
                self.assertEqual(config["labels"], {"node": True, "edge": True})

    def test_full_graph(self):
        nodes, edges = self.read_map("full")
        self.assertFalse(self.terms - nodes.keys())
        self.assertIn((BASE + "capability/shadow", "seeAlso", BASE + "shapes/capability.ttl"), edges)
        self.assertIn((BASE + "capability/agent", "type", BASE + "Capability"), edges)
        self.assertIn((BASE + "manages", "range", BASE + "Txing"), edges)

    def test_chapter_selections(self):
        _, all_edges = self.read_map("full")
        for chapter, terms in FOCUS.items():
            with self.subTest(chapter=chapter):
                nodes, edges = self.read_map(chapter)
                # Derive the expected neighborhood from the unfiltered graph.
                visible = {BASE + term for term in terms}
                for _ in range(2):
                    previous = visible.copy()
                    for a, predicate, b in all_edges:
                        if chapter != "txing" and predicate in SCHEMA:
                            continue
                        if a in previous or b in previous:
                            visible.update((a, b))
                # --type-links retains the classes of visible neighbors.
                visible |= {b for a, p, b in all_edges if p == "type" and a in visible}
                self.assertEqual(visible, set(nodes))
                predicates = {p for _, p, _ in edges}
                if chapter == "txing":
                    self.assertIn("domain", predicates)
                else:
                    self.assertIn("type", predicates)
                    self.assertFalse(SCHEMA & predicates)

    def test_source_text(self):
        for chapter in (*FOCUS, "full"):
            nodes, _ = self.read_map(chapter)
            for iri, node in nodes.items():
                if iri in self.terms:
                    with self.subTest(chapter=chapter, iri=iri):
                        for key, prop in (("label", SKOS.prefLabel), ("definition", SKOS.definition)):
                            values = self.source.objects(URIRef(iri), prop)
                            self.assertIn(node[key], {str(v) for v in values if v.language == "en"})

    def test_readiness_levels(self):
        _, edges = self.read_map("readiness")
        levels = {s for s, p, o in edges if p == "type" and o == BASE + "redcon/Level"}
        self.assertEqual(levels, {BASE + f"redcon/REDCON-{i}" for i in range(1, 5)})

    def test_agent_evidence(self):
        _, edges = self.read_map("agent")
        cap = BASE + "capability/"
        for evidence, source in (("executionEligibility", "sparkplug"), ("verifiedExecution", "agent")):
            self.assertIn((cap + "agent", "requiresEvidence", cap + evidence), edges)
            self.assertIn((cap + evidence, "evidenceFrom", cap + source), edges)


if __name__ == "__main__":
    unittest.main()
