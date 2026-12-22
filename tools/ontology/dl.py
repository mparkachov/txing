"""Isolated pyowl-core and pyHermiT worker for the ontology test suite."""

import json
from pathlib import Path
import sys

import pyhermit
import pyowl_core as owl
from rdflib import BNode, Literal, Namespace, URIRef
from rdflib.namespace import OWL, RDF, RDFS, XSD

from vocabulary import NOTES, Invalid, load, parse

TRIAL = Namespace("urn:trial:")
DECLARATIONS = {
    OWL.Class: owl.Class, OWL.NamedIndividual: owl.NamedIndividual,
    OWL.ObjectProperty: owl.ObjectProperty, OWL.DatatypeProperty: owl.DataProperty,
    OWL.AnnotationProperty: owl.AnnotationProperty,
}
DATATYPES = {XSD.boolean, XSD.integer, XSD.string}


def datatype(iri):
    if iri not in DATATYPES:
        raise Invalid(f"unsupported datatype {iri}")
    return owl.Datatype(owl.IRI(str(iri)))


def source(name, root):
    if name == "modules":
        graph, _ = load(root)
        # The local loader has checked every document IRI and import edge.
        # Exclude only the headers and known descriptive annotations.
        graph.remove((None, RDF.type, OWL.Ontology))
        for predicate in NOTES | {RDFS.label, RDFS.seeAlso, OWL.imports}:
            graph.remove((None, predicate, None))
        return graph

    fixture = "cardinality" if name == "control" else name.removesuffix("-member")
    path = root / "tests" / "reason" / f"{fixture}.ttl"
    graph = parse(path, path.name)
    if name == "control":
        restriction = graph.value(predicate=OWL.minCardinality,
                                  object=Literal(2, datatype=XSD.nonNegativeInteger), any=False)
        if restriction is None:
            raise Invalid("control requires the minimum of two in cardinality.ttl")
        graph.set((restriction, OWL.minCardinality, Literal(1, datatype=XSD.nonNegativeInteger)))
    if name == "control" or name.endswith("-member"):
        graph.add((TRIAL.witness, RDF.type, OWL.NamedIndividual))
        graph.add((TRIAL.witness, RDF.type, TRIAL.Candidate))
    return graph


def expected_axioms(graph):
    """Independently account for the RDFLib triples in the supported OWL fragment."""
    remaining = set(graph)

    def take(node, predicate):
        value = graph.value(node, predicate, any=False)
        if value is None:
            raise Invalid(f"missing {predicate} on {node}")
        remaining.discard((node, predicate, value))
        return value

    def members(node, predicate):
        head = take(node, predicate)
        seen = set()
        while head != RDF.nil:
            if not isinstance(head, BNode) or head in seen:
                raise Invalid(f"invalid list in {predicate}")
            seen.add(head)
            yield named(take(head, RDF.first))
            head = take(head, RDF.rest)

    entities = {}
    for kind, constructor in DECLARATIONS.items():
        for node in graph.subjects(RDF.type, kind):
            if isinstance(node, URIRef):
                if node in entities:
                    raise Invalid(f"unsupported multiple declarations for {node}")
                entities[node] = constructor(owl.IRI(str(node)))
                remaining.remove((node, RDF.type, kind))
                yield owl.Declaration(entities[node])

    def named(node):
        if node not in entities:
            raise Invalid(f"unsupported or undeclared entity {node}")
        return entities[node]

    def expression(node):
        if isinstance(node, URIRef):
            return named(node)
        kind = take(node, RDF.type)
        if kind == OWL.Class:
            if (node, OWL.unionOf, None) in graph:
                return owl.ObjectUnionOf(list(members(node, OWL.unionOf)))
            return owl.ObjectOneOf(list(members(node, OWL.oneOf)))
        if kind == OWL.Restriction:
            prop = named(take(node, OWL.onProperty))
            if (node, OWL.someValuesFrom, None) in graph:
                return owl.ObjectSomeValuesFrom(prop, named(take(node, OWL.someValuesFrom)))
            if (node, OWL.hasValue, None) in graph:
                return owl.ObjectHasValue(prop, named(take(node, OWL.hasValue)))
            for predicate, constructor in ((OWL.minCardinality, owl.ObjectMinCardinality),
                                           (OWL.maxCardinality, owl.ObjectMaxCardinality)):
                if (node, predicate, None) in graph:
                    count = take(node, predicate)
                    if count.datatype != XSD.nonNegativeInteger or count.ill_typed:
                        raise Invalid(f"invalid {predicate} on {prop}")
                    return constructor(int(count), prop, owl.OWL_THING)
        raise Invalid(f"unsupported class expression {node}")

    for node in graph.subjects(RDF.type, OWL.AllDifferent):
        remaining.remove((node, RDF.type, OWL.AllDifferent))
        yield owl.DifferentIndividuals(list(members(node, OWL.distinctMembers)))

    for s, p, o in list(remaining):
        if isinstance(s, BNode):
            continue
        remaining.remove((s, p, o))
        subject = named(s)
        data = isinstance(subject, owl.DataProperty)
        if p == RDF.type and o == OWL.FunctionalProperty:
            yield (owl.FunctionalDataProperty if data else owl.FunctionalObjectProperty)(subject)
        elif p == RDF.type and o == OWL.InverseFunctionalProperty:
            yield owl.InverseFunctionalObjectProperty(subject)
        elif p == RDF.type:
            yield owl.ClassAssertion(named(o), subject)
        elif p == RDFS.subClassOf:
            yield owl.SubClassOf(subject, expression(o))
        elif p == OWL.equivalentClass:
            yield owl.EquivalentClasses([subject, expression(o)])
        elif p == OWL.disjointWith:
            yield owl.DisjointClasses([subject, named(o)])
        elif p == OWL.differentFrom:
            yield owl.DifferentIndividuals([subject, named(o)])
        elif p == RDFS.domain:
            yield (owl.DataPropertyDomain if data else owl.ObjectPropertyDomain)(subject, expression(o))
        elif p == RDFS.range and data:
            yield owl.DataPropertyRange(subject, datatype(o))
        elif p == RDFS.range:
            yield owl.ObjectPropertyRange(subject, expression(o))
        elif isinstance(entities.get(p), owl.ObjectProperty):
            yield owl.ObjectPropertyAssertion(named(p), subject, named(o))
        elif isinstance(entities.get(p), owl.DataProperty) and isinstance(o, Literal):
            if o.ill_typed:
                raise Invalid(f"invalid literal {o.n3()} on {s}")
            value = owl.Literal(str(o), datatype(o.datatype or XSD.string), o.language)
            yield owl.DataPropertyAssertion(named(p), subject, value)
        else:
            raise Invalid(f"unsupported axiom {s} {p} {o}")
    if remaining:
        raise Invalid(f"unsupported anonymous structure {next(iter(remaining))}")


def snapshot(graph):
    expected = set(expected_axioms(graph))
    options = owl.LoadOptions(
        format=owl.DocumentFormat.TURTLE, backend=owl.BackendPreference.PYTHON,
        offline=True, imports=owl.ImportPolicy.RESOLVE_STRICT,
        validate_owl2_dl=True, allow_partial_rdf_mapping=False,
    )
    view = owl.load_snapshot(graph.serialize(format="nt", encoding="utf-8"), options=options)
    mapping = view.root.rdf_mapping_report
    if (not view.is_complete or view.diagnostics or view.root.diagnostics or list(view.iter_extensions())
            or not mapping or not mapping.conformant or mapping.diagnostics or mapping.unconsumed
            or mapping.consumed_triples != len(graph)):
        raise Invalid(f"incomplete OWL mapping of {len(graph)} triples: {mapping} "
                      f"{view.diagnostics} {view.root.diagnostics}")
    report = view.owl2_dl_report
    # pyowl-core 0.2.1 always includes this informational notice, even for
    # a single import-free document. Restrict datatypes and check imports here.
    if (not report or not report.conforms or not report.structural.complete
            or any(issue.severity != owl.ValidationSeverity.INFO
                   or issue.code != "OWL2DL_CLOSURE_VALIDATION_PENDING" for issue in report.issues)):
        raise Invalid(f"OWL DL validation incomplete or failed: {report}")
    actual = set(view.iter_axioms())
    if actual != expected:
        raise Invalid(f"OWL mapping changed axioms. Missing: {next(iter(expected - actual), None)}. "
                      f"Unexpected: {next(iter(actual - expected), None)}")
    return view


def evaluate(name, root):
    graph = source(name, root)
    view = snapshot(graph)
    classes = {a.entity for a in view.iter_axioms(owl.Declaration) if isinstance(a.entity, owl.Class)}
    logical = sum(isinstance(a, owl.LOGICAL_AXIOM_TYPES) for a in view.root.axioms)
    if not classes or not logical:
        raise Invalid("expected named classes and logical axioms to check")
    warnings = []
    with pyhermit.Reasoner(view, config=pyhermit.ReasonerConfig(warnings=warnings.append)) as engine:
        consistent = engine.is_consistent()
        if type(consistent) is not bool:
            raise Invalid(f"unknown consistency result {consistent!r}")
        empty = []
        if consistent:
            # Ask for each declaration explicitly. Classifying the whole hierarchy
            # costs considerably more on the portable Python backend.
            for cls in sorted(classes, key=lambda c: c.iri.value):
                result = engine.is_satisfiable(cls)
                if type(result) is not bool:
                    raise Invalid(f"unknown satisfiability result {result!r} for {cls.iri.value}")
                if not result:
                    empty.append(cls.iri.value)
        if warnings:
            raise Invalid(f"reasoner warnings: {warnings}")
        details = engine.backend.name
        if name == "modules":
            details += f", {len(graph)} triples, {logical} logical axioms, {len(classes)} named classes"
            for issue in view.owl2_dl_report.issues:
                details += f"\n  pyowl-core {issue.code} (info). Local imports checked before parsing."
        return dict(consistent=consistent, unsatisfiable=empty, details=details)


if __name__ == "__main__":
    try:
        print(json.dumps(evaluate(sys.argv[1], Path(sys.argv[2]))))
    except Exception as error:
        sys.exit(f"{type(error).__name__}: {error}")
