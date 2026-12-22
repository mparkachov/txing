"""Run local txing vocabulary checks. No external ontology resolution."""

from collections import Counter
from itertools import product
import sys

import pyshacl
from rdflib import Graph, Literal, Namespace, URIRef
from rdflib.namespace import RDF, RDFS, SH, SKOS, XSD
from rdflib.plugins.sparql import prepareQuery
from rdflib.plugins.sparql.algebra import traverse

from paths import ONTOLOGY, TOOLS
from vocabulary import (
    AWS, BASE, CAP, LEVELS, LIFECYCLE, MODULES, RED, SAREF, TXING, Invalid, Profile, fail, load, parse,
)

SHAPES = "shapes/vocabulary.ttl"
BINDINGS = "shapes/capability.ttl"
QUERY = "queries/readiness.rq"
SHAPE = Namespace(BASE + "shapes/")
# This inventory is independent of the shapes graph. Removing a target or a
# required property shape must fail even when the remaining graph conforms.
CLASS_TARGETS = {
    SHAPE.Level: (RED.Level, {RED.code, RED.postureName, RED.color, RDFS.label,
                              SKOS.altLabel, SAREF.isValueOfState}),
    SHAPE.Capability: (TXING.Capability, {CAP.presentedAs, CAP.requiresEvidence}),
    SHAPE.Evidence: (CAP.EvidenceKind, {CAP.evidenceFrom}),
    SHAPE.Message: (TXING.MessageType, {LIFECYCLE.inLifecycle, LIFECYCLE.indicates}),
}
NODE_TARGETS = {
    SHAPE.DeviceLifecycle: ({LIFECYCLE.DBIRTH, LIFECYCLE.DDATA, LIFECYCLE.DDEATH}, LIFECYCLE.inLifecycle),
    SHAPE.RigLifecycle: ({LIFECYCLE.NBIRTH, LIFECYCLE.NDATA, LIFECYCLE.NDEATH}, LIFECYCLE.inLifecycle),
    SHAPE.Live: ({LIFECYCLE.DBIRTH, LIFECYCLE.DDATA, LIFECYCLE.NBIRTH, LIFECYCLE.NDATA}, LIFECYCLE.indicates),
    SHAPE.Death: ({LIFECYCLE.DDEATH, LIFECYCLE.NDEATH}, LIFECYCLE.indicates),
    SHAPE.Agent: ({CAP.agent}, CAP.requiresEvidence),
    SHAPE.Simulation: ({CAP.simulation}, CAP.requiresEvidence),
    SHAPE.Sparkplug: ({CAP.sparkplug}, CAP.requiresEvidence),
    SHAPE.Projection: ({CAP.liveReadiness, CAP.reportedAvailability, CAP.executionEligibility}, CAP.evidenceFrom),
    SHAPE.Execution: ({CAP.verifiedExecution}, CAP.evidenceFrom),
    SHAPE.Session: ({CAP.freshSession}, CAP.evidenceFrom),
}


def check_targets(graph, shapes):
    nodes = set(shapes.subjects(RDF.type, SH.NodeShape))
    required = CLASS_TARGETS.keys() | NODE_TARGETS.keys()
    if nodes != required:
        fail(SHAPES, "targets", None, f"unexpected or missing node shapes: {sorted(nodes ^ required)}")
    properties = set(shapes.objects(None, SH.property))
    for s, p, o in shapes:
        if p == SH.deactivated:
            fail(SHAPES, "targets", s, "required checks cannot be deactivated")
        if s in nodes and (p == SH.property or (p, o) == (RDF.type, SH.NodeShape)):
            continue
        if (s in CLASS_TARGETS and p == SH.targetClass) or (s in NODE_TARGETS and p == SH.targetNode):
            continue
        if s in properties and p in {SH.path, SH.minCount, SH.maxCount, SH.datatype,
                                     SH.minLength, SH.hasValue, SH["class"]}:
            continue
        fail(SHAPES, "unsupported", s, f"unsupported shape statement {p} {o}")
    for node, (target, paths) in CLASS_TARGETS.items():
        if (set(shapes.objects(node, SH.targetClass)) != {target}
                or not any(graph.subjects(RDF.type, target))):
            fail(SHAPES, "targets", node, f"expected nonempty target class {target}")
        props = set(shapes.objects(node, SH.property))
        if {p for prop in props for p in shapes.objects(prop, SH.path)} != paths:
            fail(SHAPES, "targets", node, "required property paths have changed")
        for prop in props:
            path = shapes.value(prop, SH.path)
            if path == SAREF.isValueOfState:
                if (prop, SH.hasValue, TXING.REDCON) not in shapes:
                    fail(SHAPES, "targets", node, f"expected {path} constraint for REDCON")
            elif (prop, SH.minCount, None) not in shapes or (prop, SH.minCount, Literal(0)) in shapes:
                fail(SHAPES, "targets", node, f"missing positive minCount on {path}")
    for node, (targets, path) in NODE_TARGETS.items():
        if (set(shapes.objects(node, SH.targetNode)) != targets
                or any((t, RDF.type, None) not in graph for t in targets)):
            fail(SHAPES, "targets", node, f"expected declared targets {sorted(targets)}")
        props = set(shapes.objects(node, SH.property))
        count = 2 if node in {SHAPE.Agent, SHAPE.Simulation} else 1
        required_values = {v for prop in props for v in shapes.objects(prop, SH.hasValue)}
        if (len(required_values) != count or len(props) != count
                or any((prop, SH.path, path) not in shapes for prop in props)):
            fail(SHAPES, "targets", node, f"expected {count} hasValue constraints on {path}")


def validate_shapes(graph, shapes, source):
    try:
        ok, report, _ = pyshacl.validate(
            graph, shacl_graph=shapes, meta_shacl=True, inference="none",
            do_owl_imports=False, advanced=False, js=False,
        )
    except Exception as error:
        fail(source, "meta-shacl", None, f"could not validate shapes: {error}")
    if not isinstance(report, Graph) or not any(
        (node, SH.conforms, Literal(ok)) in report for node in report.subjects(RDF.type, SH.ValidationReport)
    ):
        fail(source, "shacl", None, "missing or inconsistent validation report")
    return ok, report


def check_shapes(root, graph, owners):
    shapes = parse(root / SHAPES, SHAPES)
    check_targets(graph, shapes)
    ok, report = validate_shapes(graph, shapes, SHAPES)
    if not ok:
        violations = []
        for result in report.subjects(RDF.type, SH.ValidationResult):
            focus = report.value(result, SH.focusNode)
            path = report.value(result, SH.resultPath)
            message = report.value(result, SH.resultMessage)
            violations.append(f"{owners.get(focus, SHAPES)} [shacl] {focus} {path}: {message}")
        raise Invalid("\n".join(sorted(violations)) or f"{SHAPES} [shacl] validation failed")


def local_only(node, source=QUERY):
    if getattr(node, "name", None) in {"ServiceGraphPattern", "DatasetClause"}:
        fail(source, "query", None, "only the local ontology graph may be queried")


def check_binding_shapes(root, graph):
    """Exercise the binding shape without persisting instances in the vocabulary."""
    shapes = parse(root / BINDINGS, BINDINGS)
    node = SHAPE.CapabilityBinding
    paths = {shapes.value(prop, SH.path) for prop in shapes.objects(node, SH.property)}
    if (set(shapes.subjects(RDF.type, SH.NodeShape)) != {node}
            or set(shapes.objects(node, SH.targetClass)) != {CAP.Binding}
            or set(shapes.objects(node, SH.targetSubjectsOf)) != {CAP.kind, CAP.shadow, CAP.boundTo}
            or not {CAP.kind, CAP.shadow} <= paths or (None, SH.deactivated, None) in shapes):
        fail(BINDINGS, "targets", node, "expected active capability binding targets and paths")
    queries = list(shapes.objects(None, SH.select))
    if len(queries) != 1 or (None, SH.ask, None) in shapes:
        fail(BINDINGS, "query", node, "expected one local SELECT constraint")
    try:
        query = prepareQuery(str(queries[0]))
        traverse(query.algebra, visitPre=lambda part: local_only(part, BINDINGS))
    except Invalid:
        raise
    except Exception as error:
        fail(BINDINGS, "query", node, f"invalid shadow name constraint: {error}")

    # Keep the vocabulary free of bindings. Exercise the shape on a copy
    # with a valid binding and three independent violations.
    sample = Namespace("urn:example:binding:")
    data = Graph() + graph
    for binding, names in [(sample.valid, ["agent"]), (sample.mismatch, ["Agent"]),
                           (sample.missing, []), (sample.multiple, ["agent", "agent"])]:
        data.add((binding, RDF.type, CAP.Binding))
        data.add((binding, CAP.kind, CAP.agent))
        for i, name in enumerate(names):
            shadow = URIRef(f"{binding}:shadow:{i}")
            data.add((binding, CAP.shadow, shadow))
            data.add((shadow, RDF.type, AWS.NamedShadow))
            data.add((shadow, AWS.shadowName, Literal(name)))
    ok, report = validate_shapes(data, shapes, BINDINGS)
    violations = Counter((report.value(r, SH.focusNode), report.value(r, SH.sourceConstraintComponent))
                         for r in report.subjects(RDF.type, SH.ValidationResult))
    expected = Counter({
        (sample.mismatch, SH.SPARQLConstraintComponent): 1,
        (sample.missing, SH.MinCountConstraintComponent): 2,  # shadow and shadow name
        (sample.multiple, SH.MaxCountConstraintComponent): 1,
    })
    if ok or violations != expected:
        fail(BINDINGS, "shacl", node, f"missing {expected - violations}, unexpected {violations - expected}")


def check_readiness(tools, graph):
    for level, code in LEVELS.items():
        if graph.value(level, RED.code) != Literal(code):
            fail("redcon.ttl", "code", level, f"expected unique integer code {code}")
        name = Literal(f"REDCON-{code}", lang="en")
        for prop in (SKOS.prefLabel, RDFS.label):
            english = {v for v in graph.objects(level, prop)
                       if isinstance(v, Literal) and (v.language or "").lower() == "en"}
            if english != {name}:
                fail("redcon.ttl", "label", level, f"expected {prop} {name.n3()}, found {sorted(english)}")
    try:
        query = prepareQuery((tools / QUERY).read_text())
        traverse(query.algebra, visitPre=local_only)
        results = graph.query(query)
        pairs = {}
        for report, target, meets, higher in results:
            if not all(isinstance(v, Literal) and v.datatype == XSD.boolean for v in (meets, higher)):
                fail(QUERY, "query", report, "expected two Boolean results per pair")
            if (report, target) in pairs:
                fail(QUERY, "query", report, f"duplicate row for target {target}")
            pairs[report, target] = (meets.toPython(), higher.toPython())
    except Invalid:
        raise
    except Exception as error:
        fail(QUERY, "query", None, f"could not evaluate readiness: {error}")
    if set(pairs) != set(product(LEVELS, repeat=2)):
        fail(QUERY, "query", None, "readiness requires all 16 report/target pairs")
    for (report, target), (meets, higher) in pairs.items():
        actual, requested = LEVELS[report], LEVELS[target]
        expected = actual == 4 if requested == 4 else actual <= requested
        if meets != expected:
            fail("redcon.ttl", "target", report, f"expected meetsTarget {target} = {expected}")
        if higher != (actual < requested):
            fail("redcon.ttl", "order", report, f"expected moreReadyThan {target} = {actual < requested}")


def main(root=ONTOLOGY, *, tools=TOOLS):
    try:
        graph, owners = load(root)
        Profile(graph, owners).check()
        check_shapes(root, graph, owners)
        check_readiness(tools, graph)
        check_binding_shapes(root, graph)
    except Invalid as error:
        print(error, file=sys.stderr)
        return 1
    print(f"PASS: {len(MODULES)} local modules, bounded OWL checks, Meta-SHACL, SHACL and "
          "16 REDCON pairs. Full OWL DL consistency is outside this check.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
