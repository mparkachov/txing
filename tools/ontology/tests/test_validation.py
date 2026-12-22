"""Exercise the CLI boundary on isolated copies, including plausible RDF edits."""

from itertools import product
import shutil
import socket

import pytest
from rdflib import Graph, URIRef

import validate
from paths import ONTOLOGY, TOOLS
from vocabulary import LEVELS, RED, Invalid, load


@pytest.fixture
def project(tmp_path):
    root = tmp_path / "ontology"
    root.mkdir()
    for path in ONTOLOGY.glob("*.ttl"):
        shutil.copy(path, root)
    shutil.copytree(ONTOLOGY / "shapes", root / "shapes")
    return root


@pytest.fixture
def tools(tmp_path):
    root = tmp_path / "tools" / "ontology"
    shutil.copytree(TOOLS / "queries", root / "queries")
    return root


def edit(path, old, new):
    source = path.read_text()
    assert old in source
    path.write_text(source.replace(old, new, 1))


def rejected(project, capsys, file, rule, detail, *, tools=TOOLS):
    assert validate.main(project, tools=tools) != 0
    out = capsys.readouterr()
    assert not out.out
    assert file in out.err and rule in out.err and detail in out.err, out.err
    assert "Traceback" not in out.err


def test_vocabulary(project, capsys):
    assert validate.main(project) == 0
    out = capsys.readouterr()
    assert "5 local modules" in out.out and "16" in out.out and "bounded" in out.out and "OWL DL" in out.out
    assert not out.err


@pytest.mark.parametrize(("prefix", "local", "namespace"), [
    ("txing", "Txing", ""),
    ("aws", "IoTThing", "aws/"),
    ("capability", "agent", "capability/"),
    ("lifecycle", "NDEATH", "lifecycle/"),
    ("redcon", "REDCON-2", "redcon/"),
])
def test_module_discovery(project, prefix, local, namespace):
    _, owners = load(project)
    iri = URIRef(f"https://txing.dev/ontology/{namespace}{local}")
    assert owners[iri] == f"{prefix}.ttl"
    lines = (project / owners[iri]).read_text().splitlines()
    assert sum(line.startswith(f"{prefix}:{local} a ") for line in lines) == 1


@pytest.mark.parametrize(("file", "old", "new", "rule", "detail"), [
    ("txing.ttl", "txing:Txing a owl:Class", "txing:Txing a [", "parse", "Turtle"),
    ("txing.ttl", "<aws.ttl>", "<https://example.invalid/aws>", "imports", "aws.ttl"),
    ("txing.ttl", "<capability.ttl>, ", "", "imports", "capability.ttl"),
    ("txing.ttl", "ontology> a owl:Ontology", "ontology/other> a owl:Ontology", "module", "ontology"),
    ("txing.ttl", "txing:watchLink txing:actionLink", "txing:watchLink txing:watchLink", "enumeration", "LinkRole"),
    ("txing.ttl", "owl:hasValue txing:watchLink", "owl:hasValue txing:actionLink", "restriction", "watchLink"),
    ("aws.ttl", "owl:someValuesFrom aws:HostingEnvironment", "owl:someValuesFrom aws:Account", "restriction", "HostedRuntime"),
    ("aws.ttl", ", owl:InverseFunctionalProperty", "", "functional", "townAccount"),
    ("lifecycle.ttl", "txing:MessageType", "txing:Missing", "reference", "Missing"),
    ("redcon.ttl", "txing:CommandIntent", "txing:Unknown", "reference", "Unknown"),
    ("redcon.ttl", "redcon:meetsTarget redcon:REDCON-4", "redcon:meetTarget redcon:REDCON-4", "reference", "meetTarget"),
    ("txing.ttl", 'skos:prefLabel "txing"@en', 'skos:prefLabel " "@en', "annotation", "Txing"),
    ("txing.ttl", 'skos:definition "A field device', 'skos:scopeNote "A field device', "annotation", "Txing"),
    ("txing.ttl", "txing:Txing a owl:Class", "txing:Txing a owl:Class, owl:ObjectProperty", "identity", "Txing"),
    ("txing.ttl", "txing:Txing a owl:Class", "txing:Txing a owl:Class .\ntxing:Txing a owl:Class", "identity", "Txing"),
    ("redcon.ttl", "redcon:code 2", "redcon:code 1", "code", "REDCON-2"),
    ("redcon.ttl", "redcon:code 4", "redcon:code 4, 3", "functional", "REDCON-4"),
    ("redcon.ttl", 'skos:prefLabel "REDCON-1"@en', 'skos:prefLabel "Ready"@en', "label", "REDCON-1"),
    ("redcon.ttl", 'rdfs:label "REDCON-2"@en', 'rdfs:label "REDCON 2"@en', "label", "REDCON-2"),
    ("redcon.ttl", 'redcon:postureName "Reduced readiness"', 'redcon:postureName ""', "shacl", "REDCON-3"),
    ("redcon.ttl", "redcon:code a owl:DatatypeProperty, owl:FunctionalProperty",
     "redcon:code a owl:DatatypeProperty", "functional", "code"),
    ("redcon.ttl", "redcon:REDCON-1 redcon:REDCON-2 redcon:REDCON-3 redcon:REDCON-4",
     "redcon:REDCON-1 redcon:REDCON-2 redcon:REDCON-3 redcon:REDCON-3", "enumeration", "Level"),
    ("redcon.ttl", "redcon:REDCON-3 redcon:REDCON-4\n)", "redcon:REDCON-3\n)", "distinct", "Level"),
    ("txing.ttl", "txing:Town txing:Rig txing:Txing )", "txing:Town txing:Rig )", "union", "representedBy"),
    ("txing.ttl", "rdfs:subClassOf txing:Txing .", "rdfs:subClassOf txing:Txing, txing:Rig .", "disjoint", "Device"),
    ("capability.ttl", 'owl:maxCardinality "1"', 'owl:maxCardinality "2"', "cardinality", "shadow"),
    ("capability.ttl", 'owl:minCardinality "1"', 'owl:minCardinality "0"', "cardinality", "shadow"),
    ("capability.ttl", "owl:maxCardinality", "owl:qualifiedCardinality", "unsupported", "qualifiedCardinality"),
    ("redcon.ttl", "redcon:meetsTarget redcon:REDCON-1, redcon:REDCON-2, redcon:REDCON-3",
     "redcon:meetsTarget redcon:REDCON-1, redcon:REDCON-2, redcon:REDCON-3, redcon:REDCON-4", "target", "REDCON-1"),
    ("redcon.ttl", "redcon:meetsTarget redcon:REDCON-4 .", "redcon:meetsTarget redcon:REDCON-3 .", "target", "REDCON-4"),
    ("redcon.ttl", "redcon:moreReadyThan redcon:REDCON-4 ;", "redcon:moreReadyThan redcon:REDCON-2 ;", "order", "REDCON-3"),
    ("redcon.ttl", 'redcon:color "Red"', 'redcon:color ""', "shacl", "REDCON-1"),
])
def test_bad_edit(project, capsys, file, old, new, rule, detail):
    edit(project / file, old, new)
    rejected(project, capsys, file, rule, detail)


@pytest.mark.parametrize(("file", "extra", "rule", "detail"), [
    ("redcon.ttl", 'redcon:REDCON-5 a owl:NamedIndividual, redcon:Level ; redcon:code 5 ; '
     'skos:prefLabel "Other"@en ; skos:definition "Another level"@en .', "enumeration", "REDCON-5"),
    ("redcon.ttl", 'redcon:REDCON-1.5 a owl:NamedIndividual, redcon:Level ; '
     'skos:prefLabel "REDCON-1.5"@en ; skos:definition "Intermediate variant"@en .',
     "enumeration", "REDCON-1.5"),
    ("redcon.ttl", "txing:Txing a owl:Class .", "ownership", "Txing"),
    ("redcon.ttl", "redcon:Level owl:complementOf txing:Availability .", "unsupported", "complementOf"),
    ("txing.ttl", "txing:Txing owl:equivalentClass txing:Device .", "unsupported", "Txing"),
    ("txing.ttl", "txing:Txing a owl:DeprecatedClass .", "unsupported", "DeprecatedClass"),
    ("txing.ttl", "redcon:Extra a owl:Class .", "ownership", "Extra"),
    ("txing.ttl", "txing:stray a owl:NamedIndividual, txing:Capability .", "ownership", "stray"),
    ("txing.ttl", "txing:Office lifecycle:projects lifecycle:rig .", "functional", "projects"),
    ("aws.ttl", "<https://txing.dev/ontology/aws> owl:imports <txing.ttl> .", "imports", "aws"),
    ("txing.ttl", 'txing:Txing skos:definition "A second definition"@EN .', "annotation", "Txing"),
    ("txing.ttl", "txing:unit a txing:TxingType .", "catalog", "unit"),
    ("txing.ttl", "[] a txing:Rig .", "catalog", "Rig"),
    ("redcon.ttl", "[] a redcon:LevelRule ; redcon:ruleLevel redcon:REDCON-4 .", "catalog", "LevelRule"),
    ("capability.ttl", "capability:power capability:dependsOn capability:ble .", "catalog", "dependsOn"),
])
def test_bad_addition(project, capsys, file, extra, rule, detail):
    with (project / file).open("a") as out:
        print(extra, file=out)
    rejected(project, capsys, file, rule, detail)


def test_missing_module(project, capsys):
    (project / "txing.ttl").unlink()
    rejected(project, capsys, "txing.ttl", "module", "missing")


def test_empty_graph(project, capsys):
    (project / "redcon.ttl").write_text("")
    rejected(project, capsys, "redcon.ttl", "module", "ontology/redcon")


def test_valid_edit(project, capsys):
    edit(project / "txing.ttl", '"txing"@en', '"txing"@en, "txing"@de')
    assert validate.main(project) == 0


@pytest.mark.parametrize(("old", "new", "rule"), [
    ("sh:minCount 1", 'sh:minCount "one"', "meta-shacl"),
    ("sh:targetClass redcon:Level", "sh:targetClass redcon:Transition", "targets"),
    ("sh:targetClass redcon:Level", "sh:deactivated true", "targets"),
    ("sh:minCount 1", "sh:minCounnt 1", "unsupported"),
])
def test_invalid_shapes(project, capsys, old, new, rule):
    edit(project / "shapes/vocabulary.ttl", old, new)
    rejected(project, capsys, "vocabulary.ttl", rule, "shapes")


def test_empty_shapes(project, capsys):
    (project / "shapes/vocabulary.ttl").write_text("")
    rejected(project, capsys, "vocabulary.ttl", "targets", "shapes")


@pytest.mark.parametrize(("old", "new", "rule"), [
    ("sh:targetClass capability:Binding", "sh:targetClass txing:Txing", "targets"),
    ("sh:path capability:shadow ;", "sh:path capability:kind ;", "targets"),
    ("sh:path capability:shadow ;\n        sh:minCount 1", "sh:path capability:shadow ;\n        sh:minCount 0", "shacl"),
    ("sh:path capability:shadow ;\n        sh:minCount 1 ; sh:maxCount 1",
     "sh:path capability:shadow ;\n        sh:minCount 1 ; sh:maxCount 2", "shacl"),
    ("sh:minCount 1", 'sh:minCount "one"', "meta-shacl"),
    ("FILTER (STR(?kind)", "FILTER (false) FILTER (STR(?kind)", "shacl"),
    ("SELECT $this ?kind ?value WHERE", "SELECT $this ?kind ?value FROM <https://example.invalid/> WHERE", "query"),
])
def test_binding_shapes(project, capsys, old, new, rule):
    edit(project / "shapes/capability.ttl", old, new)
    rejected(project, capsys, "shapes/capability.ttl", rule, "shapes")


@pytest.mark.parametrize("query", ["SELECT * WHERE { FILTER (1 = 0) }", "not a query"])
def test_query_must_run(project, tools, capsys, query):
    (tools / validate.QUERY).write_text(query)
    rejected(project, capsys, "readiness.rq", "query", "readiness", tools=tools)


def test_unexpected_module(project, capsys):
    (project / "extra.ttl").write_text("<urn:a> a <urn:b> .")
    rejected(project, capsys, "extra.ttl", "module", "unexpected")


@pytest.mark.parametrize(("file", "old", "new", "rule", "detail"), [
    ("txing.ttl", "owl:disjointWith txing:TxingType, txing:Rig", "owl:disjointWith txing:TxingType", "disjoint", "Rig"),
    ("lifecycle.ttl", "lifecycle:rig ;\n    lifecycle:indicates lifecycle:unavailable",
     "lifecycle:rig ;\n    lifecycle:indicates lifecycle:reachable", "shacl", "NDEATH"),
    ("capability.ttl", "owl:unionOf ( txing:TxingType txing:RigType )",
     "owl:unionOf ( txing:Txing txing:Rig )", "union", "declares"),
    ("capability.ttl", "owl:onProperty capability:shadow", "owl:onProperty capability:kind", "cardinality", "shadow"),
    ("capability.ttl", "rdfs:range aws:NamedShadow", "rdfs:range txing:Capability", "cardinality", "NamedShadow"),
    ("redcon.ttl", "saref:targets txing:REDCON", 'saref:targets "REDCON"', "range", "DCMD.redcon"),
    ("capability.ttl", "owl:differentFrom capability:verifiedExecution .",
     "skos:altLabel \"Eligible\"@en .", "distinct", "verifiedExecution"),
    ("capability.ttl", "capability:evidenceFrom capability:agent", "capability:evidenceFrom capability:sparkplug",
     "shacl", "verifiedExecution"),
    ("capability.ttl", "capability:requiresEvidence capability:executionEligibility, capability:verifiedExecution",
     "capability:requiresEvidence capability:executionEligibility", "shacl", "agent"),
    ("redcon.ttl", "saref:isValueOfState txing:REDCON", "saref:isValueOfState redcon:REDCON-1", "shacl", "REDCON-4"),
    ("redcon.ttl", "rdfs:range redcon:Level .", "rdfs:range txing:Txing .", "range", "moreReadyThan"),
    ("redcon.ttl", "owl:equivalentClass", "owl:equivalentProperty", "unsupported", "equivalentProperty"),
])
def test_domain_contract(project, capsys, file, old, new, rule, detail):
    edit(project / file, old, new)
    rejected(project, capsys, file, rule, detail)


@pytest.mark.parametrize(("report", "target"), list(product(LEVELS, repeat=2)))
def test_each_live_target_pair(project, report, target):
    graph, _ = load(project)
    triple = report, RED.meetsTarget, target
    expected = {
        RED["REDCON-1"]: {RED["REDCON-1"], RED["REDCON-2"], RED["REDCON-3"]},
        RED["REDCON-2"]: {RED["REDCON-2"], RED["REDCON-3"]},
        RED["REDCON-3"]: {RED["REDCON-3"]},
        RED["REDCON-4"]: {RED["REDCON-4"]},
    }
    if target in expected[report]:
        graph.remove(triple)
    else:
        graph.add(triple)
    with pytest.raises(Invalid, match=r"redcon.ttl \[target\]") as error:
        validate.check_readiness(TOOLS, graph)
    assert str(report) in str(error.value) and str(target) in str(error.value)


def test_missing_required_constraint(project, capsys):
    edit(project / "shapes/vocabulary.ttl", "sh:path capability:requiresEvidence ; sh:minCount 1",
         "sh:path capability:requiresEvidence")
    rejected(project, capsys, "vocabulary.ttl", "targets", "requiresEvidence")


def test_missing_focus_nodes(project):
    shapes = validate.parse(project / validate.SHAPES, validate.SHAPES)
    with pytest.raises(validate.Invalid, match="nonempty target"):
        validate.check_targets(Graph(), shapes)


def test_missing_report(project, capsys, monkeypatch):
    monkeypatch.setattr(validate.pyshacl, "validate", lambda *a, **k: (True, Graph(), ""))
    rejected(project, capsys, "vocabulary.ttl", "shacl", "report")


def test_no_network(project, monkeypatch):
    def deny(*args, **kwargs):
        pytest.fail("unexpected network access")

    monkeypatch.setattr(socket, "getaddrinfo", deny)
    monkeypatch.setattr(socket.socket, "connect", deny)
    assert validate.main(project) == 0


@pytest.mark.parametrize("query", [
    "SELECT * FROM <https://example.invalid/> WHERE { ?s ?p ?o }",
    "SELECT * WHERE { SERVICE <https://example.invalid/> { ?s ?p ?o } }",
])
def test_external_query_rejected_before_execution(project, tools, capsys, monkeypatch, query):
    (tools / validate.QUERY).write_text(query)
    monkeypatch.setattr(Graph, "query", lambda *a, **k: pytest.fail("external query ran"))
    rejected(project, capsys, "readiness.rq", "query", "local", tools=tools)
