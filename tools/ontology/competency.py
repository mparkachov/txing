"""Local OWL 2 test vocabulary and bounded RDF rule evaluation."""

import json
from pathlib import Path
import sys

from owlrl import OWLRL_Semantics
from rdflib import BNode, Graph, Literal, Namespace, URIRef
from rdflib.namespace import DCTERMS, OWL, RDF, RDFS, SH, XSD

from graph_cases import one, query_test, shape_test
from paths import ONTOLOGY
from vocabulary import BASE, MODULES, Invalid, Profile, load, parse

TEST = Namespace("http://www.w3.org/2007/OWL/testOntology#")
CQ = Namespace("https://w3id.org/OWLunit/ontology/")
TC = Namespace(BASE + "test#")
MF = Namespace("http://www.w3.org/2001/sw/DataAccess/tests/test-manifest#")
SHT = Namespace("http://www.w3.org/ns/shacl-test#")
GOALS = {
    TEST.PositiveEntailmentTest: TEST.conclusionOntology,
    TEST.NegativeEntailmentTest: TEST.nonConclusionOntology,
}
OWL_CASES = set(GOALS) | {TEST.ConsistencyTest, TEST.InconsistencyTest}


def string(graph, subject, predicate):
    value = one(graph, subject, predicate)
    if not isinstance(value, Literal) or not value.strip() or value.datatype not in (None, XSD.string):
        raise Invalid(f"expected a nonempty string for {predicate}")
    return str(value)


def baseline(source):
    modules = {URIRef(BASE + name): name for name in MODULES}
    if source not in modules:
        raise Invalid(f"unsupported module {source}")
    full, owners = load(ONTOLOGY)
    Profile(full, owners).check()
    entry = modules[source]
    files = [name + ".ttl" for name in (*MODULES[entry][1], entry)]
    graph = Graph()
    for triple in full:
        if owners[triple[0]] in files:
            graph.add(triple)
    return graph, files


def fixture(data, base, *, conclusion=False):
    """Allow ground facts, plus a local zero maximum for an absence witness."""
    facts = Graph().parse(data=data, format="turtle")
    if not facts or (conclusion and len(facts) != 1):
        raise Invalid("expected nonempty premises or exactly one ground conclusion")

    def individual(value):
        return isinstance(value, URIRef) and (
            value.startswith("urn:example:") or (value, RDF.type, OWL.NamedIndividual) in base
        )

    restrictions = set()
    for s, p, o in facts:
        if isinstance(s, BNode):
            continue
        if not individual(s):
            raise Invalid(f"unknown individual {s}. Use urn:example: for synthetic subjects")
        if p == RDF.type and isinstance(o, BNode) and not conclusion:
            prop = one(facts, o, OWL.onProperty)
            if (prop, RDF.type, OWL.ObjectProperty) not in base or set(facts.predicate_objects(o)) != {
                (RDF.type, OWL.Restriction), (OWL.onProperty, prop),
                (OWL.maxCardinality, Literal(0, datatype=XSD.nonNegativeInteger)),
            }:
                raise Invalid("unsupported restriction. Only a zero maximum on an object property is allowed")
            restrictions.add(o)
        elif p == RDF.type and (o, RDF.type, OWL.Class) in base and isinstance(o, URIRef):
            continue
        elif (p in {OWL.sameAs, OWL.differentFrom} or (p, RDF.type, OWL.ObjectProperty) in base) and individual(o):
            continue
        else:
            raise Invalid(f"unsupported or undeclared fixture assertion {s} {p} {o}")
    if any(isinstance(s, BNode) and s not in restrictions for s in facts.subjects()):
        raise Invalid("unsupported anonymous assertion")
    return facts


def closure(graph):
    inferred = Graph()
    inferred += graph
    rules = OWLRL_Semantics(inferred, axioms=False, daxioms=False)
    rules.closure()
    return inferred, sorted(set(rules.error_messages))


def consistent(graph, context):
    inferred, conflicts = closure(graph)
    if conflicts:
        raise Invalid(f"inconsistent {context}: " + " | ".join(conflicts))
    return inferred


def related_axioms(base, facts):
    """Expose schema edges related to the fixture and proposed conclusion."""
    classes = set(facts.objects(None, RDF.type))
    lines = set()
    for prop in set(facts.predicates()):
        for relation in (RDFS.domain, RDFS.range):
            for value in base.objects(prop, relation):
                if isinstance(value, URIRef):
                    classes.add(value)
                    lines.add(f"{prop} {relation} {value}")
        for restriction in base.subjects(OWL.onProperty, prop):
            for owner in base.subjects(RDFS.subClassOf, restriction):
                limit = base.value(restriction, OWL.maxCardinality)
                lines.add(f"{owner} {OWL.maxCardinality} {limit} on {prop}")
    for cls in classes:
        for parent in base.objects(cls, RDFS.subClassOf):
            if isinstance(parent, URIRef):
                lines.add(f"{cls} {RDFS.subClassOf} {parent}")
        for other in base.objects(cls, OWL.disjointWith):
            if other in classes:
                lines.add(f"{cls} {OWL.disjointWith} {other}")
    return "\nRelated axioms:\n" + "\n".join(sorted(lines)) if lines else ""


def logical_test(meta, case, kind, base, asserted, inferred):
    if kind not in GOALS:
        witness = fixture(string(meta, case, TEST.premiseOntology), base)
        _, errors = closure(asserted + witness)
        actual = "INCONSISTENT" if errors else "NO_CONTRADICTION"
        detail = " | ".join(errors) or "No contradiction detected by the supported rules."
        detail += related_axioms(base, (asserted - base) + witness)
        return bool(errors) == (kind == TEST.InconsistencyTest), actual, detail

    goal = fixture(string(meta, case, GOALS[kind]), base, conclusion=True)
    triple = next(iter(goal))
    detail = goal.serialize(format="nt").strip()
    if triple in inferred:
        actual = "ENTAILED"
    else:
        _, errors = closure(asserted + goal)
        if errors:
            actual = "REFUTED"
            detail += "\nAdding the conclusion produces a contradiction. " + " | ".join(errors)
        else:
            actual = "NOT_ENTAILED"
            detail += "\nNo derivation and no refutation under the supported rules."
    detail += related_axioms(base, (asserted - base) + goal)
    return (actual == "ENTAILED") == (kind == TEST.PositiveEntailmentTest), actual, detail


def check_report_fields(meta, report):
    if set(meta.predicates(report)) - {RDF.type, SH.conforms, SH.result}:
        raise Invalid("unsupported expected SHACL report field")
    results = set(meta.objects(report, SH.result))
    for result in results:
        if set(meta.predicates(result)) != {RDF.type, SH.focusNode, SH.resultPath, SH.sourceConstraintComponent}:
            raise Invalid("unsupported or missing expected SHACL result field")
    return {report} | results


def evaluate(path):
    meta = parse(path, path.name)
    subjects = set(meta.subjects(CQ.hasCompetencyQuestion))
    if len(subjects) != 1 or not isinstance(case := subjects.pop(), URIRef):
        raise Invalid("expected one named competency question")
    kind = one(meta, case, RDF.type)
    question = string(meta, case, CQ.hasCompetencyQuestion)
    assumptions = string(meta, case, RDFS.comment)
    regime = one(meta, case, TC.regime)
    source = one(meta, case, DCTERMS.source)
    subjects = {case}
    fields = {RDF.type, CQ.hasCompetencyQuestion, RDFS.comment, TC.regime, DCTERMS.source, TC.given}
    if kind in OWL_CASES:
        if regime != TC.RL or one(meta, case, TEST.semantics) != TEST["RDF-BASED"]:
            raise Invalid("unsupported OWL semantics. Expected RDF-BASED and the RL rule regime")
        fields |= {TEST.semantics, TEST.premiseOntology}
        if kind in GOALS:
            fields.add(GOALS[kind])
    elif kind == MF.QueryEvaluationTest:
        if regime not in {TC.RL, TC.Asserted}:
            raise Invalid(f"unsupported SPARQL regime {regime}")
        fields |= {CQ.hasSPARQLUnitTest, CQ.hasExpectedResult}
    elif kind == SHT.Validate:
        if regime != TC.Asserted:
            raise Invalid("unsupported SHACL regime. Use tc:Asserted")
        fields |= {TC.shapes, MF.result}
        subjects |= check_report_fields(meta, one(meta, case, MF.result))
    else:
        raise Invalid(f"unsupported case kind {kind}")
    if unexpected := set(meta.predicates(case)) - fields:
        raise Invalid(f"unsupported case fields {unexpected}")
    if set(meta.subjects()) != subjects:
        raise Invalid("unexpected resources outside the single case and its expected report")

    base, files = baseline(source)
    asserted = base
    inferred = consistent(base, "module baseline")
    # Background facts must be consistent even for an expected contradiction.
    if (case, TC.given, None) in meta:
        asserted = asserted + fixture(string(meta, case, TC.given), base)
        inferred = consistent(asserted, "background premises")
    if kind in GOALS:
        asserted = asserted + fixture(string(meta, case, TEST.premiseOntology), base)
        inferred = consistent(asserted, "entailment premises")
    if kind == MF.QueryEvaluationTest:
        passed, actual, detail = query_test(
            asserted if regime == TC.Asserted else inferred,
            string(meta, case, CQ.hasSPARQLUnitTest), string(meta, case, CQ.hasExpectedResult),
        )
    elif kind == SHT.Validate:
        passed, actual, detail = shape_test(
            asserted, string(meta, case, TC.shapes), meta, one(meta, case, MF.result),
        )
    else:
        passed, actual, detail = logical_test(meta, case, kind, base, asserted, inferred)
    semantics = "asserted graph" if regime == TC.Asserted else "bounded OWL RL/RDF rules, no DL verdict"
    return passed, "\n".join([
        f"{case} — {question}", assumptions, "Sources: " + ", ".join(files),
        f"Semantics: {semantics}", f"Test: {kind}", f"Actual: {actual}", detail,
    ])


if __name__ == "__main__":
    try:
        print(json.dumps(evaluate(Path(sys.argv[1]))))
    except Exception as error:
        sys.exit(f"{type(error).__name__}: {error}")
