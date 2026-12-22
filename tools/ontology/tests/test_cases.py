"""Exercise the same isolated runner used by interactive claims."""

import socket
import subprocess

import pytest

import cases
import competency
from paths import ONTOLOGY

SAVED = ONTOLOGY / "tests" / "cases"
PATHS = sorted(SAVED.glob("*.ttl"))


def test_saved_suite_present():
    required = {
        "managed", "rig-txing", "with-aws", "without-aws", "shadow-aliases",
        "distinct-shadows", "agent-evidence", "targets", "sleep-ask", "sleep-open", "shadow-graph",
        "redcon-names",
    }
    assert required <= {path.stem for path in PATHS}
    for path in PATHS:
        graph = competency.parse(path, path.name)
        assert [str(s) for s in graph.subjects(competency.CQ.hasCompetencyQuestion)] == [
            f"{competency.BASE}tests/{path.stem}"
        ]


def test_repository_relative_case(monkeypatch, tmp_path):
    monkeypatch.chdir(tmp_path)
    path = "ontology/tests/cases/managed.ttl"
    result = cases.run(path)
    assert result.passed and result.text.startswith(f"PASS {path}\n"), result.text


@pytest.mark.parametrize("path", PATHS, ids=[path.stem for path in PATHS])
def test_saved_case(path):
    result = cases.run(path)
    assert result.passed, result.text


def variant(tmp_path, name, old, new):
    source = (SAVED / f"{name}.ttl").read_text()
    assert old in source
    path = tmp_path / "interactive.ttl"
    path.write_text(source.replace(old, new, 1))
    return path


def test_wrong_direction_then_correct_fixture(tmp_path):
    path = variant(tmp_path, "managed",
                   "<urn:example:rig> txing:manages <urn:example:subject>",
                   "<urn:example:subject> txing:manages <urn:example:rig>")
    bad = cases.run(path)
    assert not bad.passed and "Actual: REFUTED" in bad.text and "Disjoint" in bad.text
    path.write_bytes((SAVED / "managed.ttl").read_bytes())
    good = cases.run(path)
    assert good.passed and "Actual: ENTAILED" in good.text


def test_expected_contradiction_is_a_pass():
    result = cases.run(SAVED / "rig-txing.ttl")
    assert result.passed and "Actual: INCONSISTENT" in result.text
    assert "ontology/Txing" in result.text and "ontology/Rig" in result.text


def test_open_claim_vs_empty_answer(tmp_path):
    passed, text = competency.evaluate(SAVED / "sleep-open.ttl")
    assert passed and "Actual: NOT_ENTAILED" in text
    path = variant(tmp_path, "targets", "?report redcon:meetsTarget ?target",
                   "?report redcon:meetsTarget ?target FILTER (?report = redcon:REDCON-1 && ?target = redcon:REDCON-4)")
    passed, text = competency.evaluate(path)
    assert not passed and "Actual: SELECT 0" in text and "REFUTED" not in text


def test_labels_do_not_determine_answer(tmp_path):
    path = variant(tmp_path, "managed", "Must a subject managed by a rig be a txing?",
                   "Unrelated prose claims a rig is a txing.")
    passed, text = competency.evaluate(path)
    assert passed and "Actual: ENTAILED" in text
    assert "ontology/manages" in text and "range" in text and "ontology/Txing" in text


def test_query_uses_requested_graph(tmp_path):
    source = (SAVED / "sleep-ask.ttl").read_text()
    path = tmp_path / "inferred.ttl"
    source = source.replace("ASK { redcon:REDCON-1 redcon:meetsTarget redcon:REDCON-4 }",
        "ASK { redcon:REDCON-1 a <https://saref.etsi.org/core/StateValue> }")
    path.write_text(source)
    passed, text = competency.evaluate(path)
    assert passed and "ASK false" in text
    path.write_text(source.replace("tc:Asserted", "tc:RL"))
    passed, text = competency.evaluate(path)
    assert not passed and "ASK true" in text


def test_consistency_guard_before_expected_contradiction(monkeypatch):
    base, files = competency.baseline(competency.URIRef(competency.BASE.rstrip("/")))
    base += competency.fixture("""
        @prefix txing: <https://txing.dev/ontology/> .
        <urn:example:conflict> a txing:Txing, txing:Rig .
    """, base)
    monkeypatch.setattr(competency, "baseline", lambda source: (base, files))
    with pytest.raises(ValueError, match="inconsistent module baseline"):
        competency.evaluate(SAVED / "rig-txing.ttl")


def test_stray_facts_cannot_be_ignored(tmp_path):
    path = tmp_path / "unexpected.ttl"
    path.write_text((SAVED / "managed.ttl").read_text() + "\n<urn:example:other> a t:ConsistencyTest .")
    with pytest.raises(ValueError, match="unexpected"):
        competency.evaluate(path)


def test_no_network(monkeypatch):
    def deny(*args, **kwargs):
        pytest.fail("unexpected network access")

    monkeypatch.setattr(socket, "getaddrinfo", deny)
    monkeypatch.setattr(socket.socket, "connect", deny)
    for name in ("managed", "shadow-graph", "agent-evidence"):
        assert competency.evaluate(SAVED / f"{name}.ttl")[0]


@pytest.mark.parametrize(("name", "old", "new", "error"), [
    ("managed", "t:RDF-BASED", "t:DIRECT", "unsupported OWL semantics"),
    ("managed", "txing:manages", "txing:unknown", "undeclared"),
    ("managed", "txing:manages", "<http://www.w3.org/2002/07/owl#imports>", "unsupported"),
    ("managed", "txing:manages <urn:example:subject> .",
     "txing:manages <urn:example:subject> . <urn:example:subject> a txing:Rig .", "inconsistent entailment"),
    ("rig-txing", "a txing:Rig .", "a txing:Rig, txing:Txing .", "inconsistent background"),
    ("without-aws", 'owl:maxCardinality "0"', 'owl:maxCardinality "2"', "unsupported restriction"),
    ("sleep-ask", "tc:Asserted", "tc:Unknown", "unsupported"),
    ("sleep-ask", "redcon:meetsTarget", "redcon:typo", "undeclared"),
    ("sleep-ask", "redcon:meetsTarget", "redcon:meetsTarget/redcon:typo", "undeclared"),
    ("sleep-ask", "ASK { redcon:REDCON-1 redcon:meetsTarget redcon:REDCON-4 }",
     "ASK { SERVICE <https://example.invalid/> { ?s ?p ?o } }", "local"),
    ("sleep-ask", "ASK {", "ASK FROM <https://example.invalid/> {", "local"),
    ("sleep-ask", "ASK { redcon:REDCON-1 redcon:meetsTarget redcon:REDCON-4 }",
     "ASK { FILTER EXISTS { SERVICE <https://example.invalid/> { ?s ?p ?o } } }", "local"),
    ("sleep-ask", '"boolean": false', '"boolean": 0', "boolean"),
    ("shadow-graph", "sh:targetClass capability:Binding", "sh:targetClass capability:AvailabilityReport", "empty"),
    ("shadow-graph", "sh:maxCount 1", "sh:deactivated true", "unsupported"),
    ("shadow-graph", "sh:maxCount 1", "sh:class capability:Typo", "undeclared"),
    ("shadow-graph", "sh:MaxCountConstraintComponent", "sh:MaxCountConstraintComponent ; sh:message 'ignored'",
     "unsupported"),
])
def test_inconclusive_cases(tmp_path, name, old, new, error):
    path = variant(tmp_path, name, old, new)
    with pytest.raises(ValueError, match=error):
        competency.evaluate(path)


@pytest.mark.parametrize(("name", "old", "new", "actual"), [
    ("shadow-graph", "sh:MaxCountConstraintComponent", "sh:MinCountConstraintComponent", "MaxCount"),
    ("shadow-graph", "sh:focusNode <urn:example:binding>", "sh:focusNode <urn:example:b>", "urn:example:binding"),
    ("shadow-graph", "sh:maxCount 1", "sh:maxCount 2", "CONFORMS"),
    ("agent-evidence", 'capability/agent"', 'capability/sparkplug"', "verifiedExecution"),
    ("sleep-ask", '"boolean": false', '"boolean": true', "ASK false"),
    ("distinct-shadows", "owl:differentFrom", "owl:sameAs", "NO_CONTRADICTION"),
    ("without-aws", "a txing:Txing,", "txing:representedBy <urn:example:entry> ; a txing:Txing,", "INCONSISTENT"),
])
def test_wrong_expectation(tmp_path, name, old, new, actual):
    path = variant(tmp_path, name, old, new)
    passed, text = competency.evaluate(path)
    assert not passed and actual in text


def test_timeout():
    result = cases.run(SAVED / "managed.ttl", timeout=0.001)
    assert not result.passed and "TIMEOUT" in result.text and "No verdict" in result.text


@pytest.mark.parametrize(("code", "partial"), [(0, ""), (0, "[true, null]"), (1, '[true, "PASS"]')])
def test_incomplete_worker(monkeypatch, code, partial):
    monkeypatch.setattr(subprocess, "run",
                        lambda *a, **k: subprocess.CompletedProcess(a, code, partial, ""))
    result = cases.run(SAVED / "managed.ttl")
    assert not result.passed and "No verdict" in result.text
