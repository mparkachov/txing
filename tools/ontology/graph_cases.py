"""SPARQL Results JSON comparisons and SHACL report comparisons for saved cases."""

from collections import Counter
import json

import pyshacl
from rdflib import Graph, Literal, URIRef
from rdflib.namespace import RDF, SH
from rdflib.paths import Path as PropertyPath
from rdflib.plugins.sparql import prepareQuery
from rdflib.plugins.sparql.algebra import traverse

from validate import local_only
from vocabulary import BASE, Invalid


def one(graph, subject, predicate):
    values = list(graph.objects(subject, predicate))
    if len(values) != 1:
        raise Invalid(f"{subject} requires exactly one {predicate}")
    return values[0]


def check_term(graph, term):
    if isinstance(term, URIRef) and term.startswith(BASE) and (term, RDF.type, None) not in graph:
        raise Invalid(f"undeclared ontology term {term}")


def rows(document, ordered):
    header = document["head"]["vars"]
    bindings = document["results"]["bindings"]
    if not isinstance(header, list) or not isinstance(bindings, list):
        raise Invalid("expected SELECT head.vars and results.bindings arrays")
    for row in bindings:
        if not isinstance(row, dict) or set(row) - set(header):
            raise Invalid("unexpected binding outside the SELECT header")
        for term in row.values():
            if term["type"] not in {"uri", "literal"} or not isinstance(term["value"], str):
                raise Invalid("expected a stable IRI or literal binding")
    # Keep duplicate solutions. Object member order has no meaning in JSON.
    keys = [json.dumps(row, sort_keys=True) for row in bindings]
    return header, keys if ordered else Counter(keys)


def query_test(graph, query_text, expected_text):
    expected = json.loads(expected_text)
    query = prepareQuery(query_text)
    if query.algebra.name not in {"SelectQuery", "AskQuery"}:
        raise Invalid("unsupported query. Expected SELECT or ASK")
    ordered = False

    def inspect(node):
        nonlocal ordered
        local_only(node, "competency case")
        if getattr(node, "name", None) == "OrderBy":
            ordered = True
        # RDFLib's algebra visitor treats a compiled path as a leaf.
        if isinstance(node, PropertyPath):
            for child in vars(node).values():
                traverse(child, visitPre=inspect)
        check_term(graph, node)

    traverse(query.algebra, visitPre=inspect)
    result = graph.query(query)
    actual = json.loads(result.serialize(format="json"))
    if result.type == "ASK":
        for doc in (expected, actual):
            if set(doc) != {"head", "boolean"} or type(doc["boolean"]) is not bool:
                raise Invalid("expected a SPARQL Results JSON boolean")
        matches = actual["boolean"] == expected["boolean"]
        answer = "ASK " + json.dumps(actual["boolean"])
    else:
        if set(expected) != {"head", "results"}:
            raise Invalid("expected SPARQL SELECT Results JSON")
        matches = rows(actual, ordered) == rows(expected, ordered)
        answer = f"SELECT {len(actual['results']['bindings'])} rows"
    detail = "Bindings: " + json.dumps(actual, sort_keys=True)
    if not matches:
        detail += "\nExpected JSON: " + json.dumps(expected, sort_keys=True)
    return matches, answer, detail


def check_focus(graph, shapes):
    """Only allow local, active SHACL Core property constraints on named targets."""
    nodes = set(shapes.subjects(RDF.type, SH.NodeShape))
    if not nodes:
        raise Invalid("missing SHACL node shape")
    properties = set(shapes.objects(None, SH.property))
    constraints = {SH.minCount, SH.maxCount, SH.hasValue, SH.datatype, SH["class"]}
    for subject, predicate, obj in shapes:
        check_term(graph, obj)
        if subject in nodes and (predicate in {SH.property, SH.targetClass, SH.targetNode}
                                 or (predicate, obj) == (RDF.type, SH.NodeShape)):
            continue
        if subject in properties and predicate in constraints | {SH.path}:
            continue
        raise Invalid(f"unsupported shape statement {subject} {predicate} {obj}")
    for node in nodes:
        if not any(shapes.objects(node, SH.property)):
            raise Invalid(f"missing property constraints on {node}")
        classes = set(shapes.objects(node, SH.targetClass))
        targets = set(shapes.objects(node, SH.targetNode))
        if (not classes and not targets or any((None, RDF.type, c) not in graph for c in classes)
                or any((t, None, None) not in graph for t in targets)):
            raise Invalid(f"empty SHACL target on {node}")
    for prop in properties:
        path = one(shapes, prop, SH.path)
        if not isinstance(path, URIRef) or not set(shapes.predicates(prop)) & constraints:
            raise Invalid(f"expected constrained IRI path on {prop}")


def report_rows(graph, report):
    if (report, RDF.type, SH.ValidationReport) not in graph:
        raise Invalid("missing SHACL ValidationReport")
    conforms = one(graph, report, SH.conforms)
    if conforms not in {Literal(True), Literal(False)}:
        raise Invalid("expected a Boolean sh:conforms")
    violations = Counter()
    for result in graph.objects(report, SH.result):
        if (result, RDF.type, SH.ValidationResult) not in graph:
            raise Invalid("missing SHACL ValidationResult")
        row = tuple(one(graph, result, p) for p in (SH.focusNode, SH.resultPath, SH.sourceConstraintComponent))
        violations[row] += 1
    if bool(violations) == bool(conforms):
        raise Invalid("SHACL report disagrees with sh:conforms")
    return violations


def shape_test(graph, shapes_text, meta, expected_node):
    expected = report_rows(meta, expected_node)
    shapes = Graph().parse(data=shapes_text, format="turtle")
    check_focus(graph, shapes)
    ok, report, _ = pyshacl.validate(
        graph, shacl_graph=shapes, inference="none", meta_shacl=True,
        do_owl_imports=False, advanced=False, js=False,
    )
    if not isinstance(report, Graph):
        raise Invalid(f"incomplete SHACL report {report}")
    reports = list(report.subjects(RDF.type, SH.ValidationReport))
    if len(reports) != 1:
        raise Invalid("expected exactly one SHACL report")
    actual = report_rows(report, reports[0])
    if ok is not (not actual):
        raise Invalid("SHACL engine and report disagree")

    def describe(violations):
        return "\n".join(f"Focus {s}, path {p}, constraint {c}" for s, p, c in sorted(violations.elements()))

    detail = describe(actual) or "No violations."
    if expected != actual:
        detail += "\nExpected: " + (describe(expected) or "conformance")
    return expected == actual, "CONFORMS" if ok else "VIOLATION", detail
