"""Exercise the CLI boundary on isolated copies, including plausible RDF edits."""

from itertools import product
import shutil
import socket

import pytest
from rdflib import Graph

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
    assert "16" in out.out and "bounded" in out.out and "OWL DL" in out.out
    assert not out.err


@pytest.mark.parametrize(("file", "old", "new", "rule", "detail"), [
    ("core.ttl", ":Txing a owl:Class", ":Txing a [", "parse", "Turtle"),
    ("redcon.ttl", "<core.ttl>", "<https://example.invalid/core>", "imports", "core.ttl"),
    ("capabilities.ttl", "owl:imports <core.ttl> ;", "", "imports", "core.ttl"),
    ("core.ttl", "ontology/core>", "ontology/other>", "module", "ontology/core"),
    ("redcon.ttl", "core:CommandIntent", "core:Unknown", "reference", "Unknown"),
    ("redcon.ttl", ":meetsTarget :REDCON-4", ":meetTarget :REDCON-4", "reference", "meetTarget"),
    ("core.ttl", 'skos:prefLabel "txing"@en', 'skos:prefLabel " "@en', "annotation", "Txing"),
    ("core.ttl", 'skos:definition "A field device', 'skos:scopeNote "A field device', "annotation", "Txing"),
    ("core.ttl", ":Txing a owl:Class", ":Txing a owl:Class, owl:ObjectProperty", "identity", "Txing"),
    ("core.ttl", ":Txing a owl:Class", ":Txing a owl:Class .\n:Txing a owl:Class", "identity", "Txing"),
    ("redcon.ttl", ":code 2", ":code 1", "code", "REDCON-2"),
    ("redcon.ttl", ":code 4", ":code 4, 3", "functional", "REDCON-4"),
    ("redcon.ttl", 'skos:prefLabel "REDCON-1"@en', 'skos:prefLabel "Ready"@en', "label", "REDCON-1"),
    ("redcon.ttl", 'rdfs:label "REDCON-2"@en', 'rdfs:label "REDCON 2"@en', "label", "REDCON-2"),
    ("redcon.ttl", ':postureName "Reduced readiness"', ':postureName ""', "shacl", "REDCON-3"),
    ("redcon.ttl", ":code a owl:DatatypeProperty, owl:FunctionalProperty",
     ":code a owl:DatatypeProperty", "functional", "code"),
    ("redcon.ttl", ":REDCON-1 :REDCON-2 :REDCON-3 :REDCON-4",
     ":REDCON-1 :REDCON-2 :REDCON-3 :REDCON-3", "enumeration", "Level"),
    ("redcon.ttl", "owl:distinctMembers ( :REDCON-1 :REDCON-2 :REDCON-3 :REDCON-4 )",
     "owl:distinctMembers ( :REDCON-1 :REDCON-2 :REDCON-3 )", "distinct", "Level"),
    ("core.ttl", "owl:unionOf ( :Txing :Rig )", "owl:unionOf ( :Txing :Txing )", "union", "representedBy"),
    ("core.ttl", "rdfs:subClassOf :Txing .", "rdfs:subClassOf :Txing, :Rig .", "disjoint", "Device"),
    ("capabilities.ttl", 'owl:maxCardinality "1"', 'owl:maxCardinality "2"', "cardinality", "shadow"),
    ("capabilities.ttl", "owl:maxCardinality", "owl:minCardinality", "unsupported", "minCardinality"),
    ("redcon.ttl", ":meetsTarget :REDCON-1, :REDCON-2, :REDCON-3",
     ":meetsTarget :REDCON-1, :REDCON-2, :REDCON-3, :REDCON-4", "target", "REDCON-1"),
    ("redcon.ttl", ":meetsTarget :REDCON-4 .", ":meetsTarget :REDCON-3 .", "target", "REDCON-4"),
    ("redcon.ttl", ":moreReadyThan :REDCON-4 ;", ":moreReadyThan :REDCON-2 ;", "order", "REDCON-3"),
    ("redcon.ttl", ':color "Red"', ':color ""', "shacl", "REDCON-1"),
])
def test_bad_edit(project, capsys, file, old, new, rule, detail):
    edit(project / file, old, new)
    rejected(project, capsys, file, rule, detail)


@pytest.mark.parametrize(("file", "extra", "rule", "detail"), [
    ("redcon.ttl", ':REDCON-5 a owl:NamedIndividual, :Level ; :code 5 ; '
     'skos:prefLabel "Other"@en ; skos:definition "Another level"@en .', "enumeration", "REDCON-5"),
    ("redcon.ttl", ':REDCON-1.5 a owl:NamedIndividual, :Level ; '
     'skos:prefLabel "REDCON-1.5"@en ; skos:definition "Intermediate variant"@en .',
     "enumeration", "REDCON-1.5"),
    ("redcon.ttl", "core:Txing a owl:Class .", "ownership", "Txing"),
    ("redcon.ttl", ":Level owl:complementOf core:Availability .", "unsupported", "complementOf"),
    ("core.ttl", ":Txing owl:equivalentClass :Device .", "unsupported", "Txing"),
    ("core.ttl", ":Txing a owl:DeprecatedClass .", "unsupported", "DeprecatedClass"),
    ("core.ttl", ":Device rdfs:subClassOf <https://txing.dev/ontology/redcon#Transition> .",
     "imports", "Transition"),
    ("core.ttl", ':Txing skos:definition "A second definition"@EN .', "annotation", "Txing"),
    ("core.ttl", ":unit a :TxingType .", "catalog", "unit"),
    ("core.ttl", "[] a :Rig .", "catalog", "Rig"),
    ("redcon.ttl", "[] a :LevelRule ; :level :REDCON-4 .", "catalog", "LevelRule"),
    ("capabilities.ttl", "cap:power cap:dependsOn cap:ble .", "catalog", "dependsOn"),
])
def test_bad_addition(project, capsys, file, extra, rule, detail):
    with (project / file).open("a") as out:
        print(extra, file=out)
    rejected(project, capsys, file, rule, detail)


def test_missing_module(project, capsys):
    (project / "core.ttl").unlink()
    rejected(project, capsys, "core.ttl", "module", "missing")


def test_empty_graph(project, capsys):
    (project / "redcon.ttl").write_text("")
    rejected(project, capsys, "redcon.ttl", "module", "ontology/redcon")


def test_valid_edit(project, capsys):
    edit(project / "core.ttl", '"txing"@en', '"txing"@en, "txing"@de')
    assert validate.main(project) == 0


@pytest.mark.parametrize(("old", "new", "rule"), [
    ("sh:minCount 1", 'sh:minCount "one"', "meta-shacl"),
    ("sh:targetClass red:Level", "sh:targetClass red:Transition", "targets"),
    ("sh:targetClass red:Level", "sh:deactivated true", "targets"),
    ("sh:minCount 1", "sh:minCounnt 1", "unsupported"),
])
def test_invalid_shapes(project, capsys, old, new, rule):
    edit(project / "shapes/vocabulary.ttl", old, new)
    rejected(project, capsys, "vocabulary.ttl", rule, "shapes")


def test_empty_shapes(project, capsys):
    (project / "shapes/vocabulary.ttl").write_text("")
    rejected(project, capsys, "vocabulary.ttl", "targets", "shapes")


@pytest.mark.parametrize("query", ["SELECT * WHERE { FILTER (1 = 0) }", "not a query"])
def test_query_must_run(project, tools, capsys, query):
    (tools / validate.QUERY).write_text(query)
    rejected(project, capsys, "readiness.rq", "query", "readiness", tools=tools)


def test_unexpected_module(project, capsys):
    (project / "extra.ttl").write_text("<urn:a> a <urn:b> .")
    rejected(project, capsys, "extra.ttl", "module", "unexpected")


@pytest.mark.parametrize(("file", "old", "new", "rule", "detail"), [
    ("core.ttl", "owl:disjointWith :TxingType, :Rig", "owl:disjointWith :TxingType", "disjoint", "Rig"),
    ("core.ttl", ":inLifecycle :rig ; :indicates :unavailable",
     ":inLifecycle :rig ; :indicates :reachable", "shacl", "NDEATH"),
    ("capabilities.ttl", "owl:unionOf ( core:TxingType core:RigType )",
     "owl:unionOf ( core:Txing core:Rig )", "union", "declares"),
    ("capabilities.ttl", "owl:onProperty cap:shadow", "owl:onProperty cap:kind", "cardinality", "shadow"),
    ("capabilities.ttl", "rdfs:range core:NamedShadow", "rdfs:range cap:Capability", "cardinality", "NamedShadow"),
    ("redcon.ttl", "saref:targets :REDCON", 'saref:targets "REDCON"', "range", "DCMD.redcon"),
    ("capabilities.ttl", "owl:differentFrom cap:verifiedExecution .",
     "skos:altLabel \"Eligible\"@en .", "distinct", "verifiedExecution"),
    ("capabilities.ttl", "cap:evidenceFrom cap:agent", "cap:evidenceFrom cap:sparkplug",
     "shacl", "verifiedExecution"),
    ("capabilities.ttl", "cap:requiresEvidence cap:executionEligibility, cap:verifiedExecution",
     "cap:requiresEvidence cap:executionEligibility", "shacl", "agent"),
    ("redcon.ttl", "saref:isValueOfState :REDCON", "saref:isValueOfState :REDCON-1", "shacl", "REDCON-4"),
    ("redcon.ttl", "rdfs:range :Level .", "rdfs:range core:Txing .", "range", "moreReadyThan"),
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
    edit(project / "shapes/vocabulary.ttl", "sh:path cap:requiresEvidence ; sh:minCount 1",
         "sh:path cap:requiresEvidence")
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
