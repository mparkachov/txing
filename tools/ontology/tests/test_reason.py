"""Test OWL DL reasoning on the working tree, isolated controls and bad inputs."""

import json
import shutil
import subprocess
import sys
from unittest.mock import Mock

import pytest

import dl
import validate
from paths import ONTOLOGY, TOOLS
from vocabulary import RED, Invalid

EXPECTED = {
    "control": "CONSISTENT",
    "disjoint": "CONSISTENT, UNSATISFIABLE urn:trial:Candidate",
    "disjoint-member": "INCONSISTENT",
    "cardinality": "CONSISTENT, UNSATISFIABLE urn:trial:Candidate",
    "cardinality-member": "INCONSISTENT",
}


def run(name, root=ONTOLOGY):
    """Keep the wall-clock limit outside the process that runs the native engine."""
    try:
        job = subprocess.run(
            [sys.executable, "-m", "dl", name, str(root)], cwd=TOOLS,
            timeout=20, capture_output=True, text=True,
        )
    except subprocess.TimeoutExpired as error:
        raise Invalid(f"TIMEOUT {name} after {error.timeout}s. No verdict.") from error
    if job.returncode or job.stderr:
        explanation = job.stderr.strip() or f"worker exited {job.returncode}"
        raise Invalid(f"INCONCLUSIVE {name}: {explanation}")
    try:
        reply = json.loads(job.stdout)
        consistent = reply["consistent"]
        unsatisfiable = reply["unsatisfiable"]
        details = reply["details"]
        if (type(consistent) is not bool or not isinstance(unsatisfiable, list)
                or not all(isinstance(iri, str) and iri for iri in unsatisfiable)
                or (not consistent and unsatisfiable) or not isinstance(details, str) or not details):
            raise ValueError
    except (ValueError, KeyError, TypeError) as error:
        raise Invalid(f"INCONCLUSIVE {name}: incomplete worker result") from error

    print(f"{name} | {details}")
    if not consistent:
        return "INCONSISTENT"
    if unsatisfiable:
        return "CONSISTENT, UNSATISFIABLE " + ", ".join(unsatisfiable)
    return "CONSISTENT"


@pytest.fixture(scope="module")
def controls():
    # Share the five results with the live graph test without relying on test order.
    return {name: run(name) for name in EXPECTED}


@pytest.mark.xdist_group("dl-controls")
@pytest.mark.parametrize("name", EXPECTED)
def test_isolated_control(controls, name):
    assert controls[name] == EXPECTED[name]


@pytest.mark.xdist_group("dl-controls")
def test_working_tree_ontology(controls):
    assert controls == EXPECTED, "Failed controls prevent a reliable module verdict"
    assert run("modules") == "CONSISTENT"


@pytest.mark.parametrize("reply", [
    "", "{}", "null", "true",
    '{"consistent": null, "unsatisfiable": [], "details": "unknown"}',
    '{"consistent": true, "unsatisfiable": null, "details": "no classification"}',
])
def test_incomplete_worker_reply(monkeypatch, reply):
    monkeypatch.setattr(subprocess, "run", lambda *a, **kw: subprocess.CompletedProcess([], 0, reply, ""))
    with pytest.raises(Invalid, match="INCONCLUSIVE"):
        run("modules")


def test_timeout(monkeypatch):
    def stalled(cmd, **kwargs):
        raise subprocess.TimeoutExpired(cmd, kwargs["timeout"])

    monkeypatch.setattr(subprocess, "run", stalled)
    with pytest.raises(Invalid, match="TIMEOUT"):
        run("modules")


@pytest.mark.parametrize(("exit_code", "stderr"), [(1, ""), (0, "unsupported axiom")])
def test_worker_failure_overrides_apparent_success(monkeypatch, exit_code, stderr):
    reply = '{"consistent": true, "unsatisfiable": [], "details": "test"}'
    job = subprocess.CompletedProcess([], exit_code, reply, stderr)
    monkeypatch.setattr(subprocess, "run", lambda *a, **kw: job)
    with pytest.raises(Invalid, match="INCONCLUSIVE"):
        run("modules")


def test_partial_rdf_mapping(monkeypatch):
    graph = dl.source("disjoint", ONTOLOGY)
    view = dl.snapshot(graph)
    partial = Mock(wraps=view, diagnostics=(), is_complete=True)
    partial.root.diagnostics = ()
    partial.root.rdf_mapping_report.conformant = False
    partial.iter_extensions.return_value = iter(())
    monkeypatch.setattr(dl.owl, "load_snapshot", lambda *args, **kw: partial)
    with pytest.raises(Invalid, match="incomplete OWL mapping"):
        dl.snapshot(graph)


def test_dropped_axiom_despite_complete_mapping(monkeypatch):
    graph = dl.source("cardinality", ONTOLOGY)
    owl = dl.owl
    original = owl.OntologySnapshot.iter_axioms

    def drop_restriction(view, *args, **kwargs):
        for axiom in original(view, *args, **kwargs):
            if not (isinstance(axiom, owl.SubClassOf)
                    and isinstance(axiom.super_class, owl.ObjectMinCardinality)):
                yield axiom

    monkeypatch.setattr(owl.OntologySnapshot, "iter_axioms", drop_restriction)
    with pytest.raises(Invalid, match="Missing: .*ObjectMinCardinality"):
        dl.snapshot(graph)


@pytest.mark.parametrize("result", [None, "unknown", 1])
def test_unknown_class_answer(monkeypatch, result):
    monkeypatch.setattr(dl.pyhermit.Reasoner, "is_satisfiable", lambda self, cls: result)
    with pytest.raises(Invalid, match="unknown satisfiability"):
        dl.evaluate("control", ONTOLOGY)


@pytest.fixture
def project(tmp_path):
    return shutil.copytree(ONTOLOGY, tmp_path / "ontology")


def test_enumerated_class_can_be_impossible_even_when_validation_passes(project):
    # Keep the four values, but give each the type the new subclass excludes.
    module = project / "redcon.ttl"
    with module.open("a") as out:
        for n in range(1, 5):
            print(f"redcon:REDCON-{n} a saref:State .", file=out)
        print('''
redcon:OtherLevel a owl:Class ; rdfs:subClassOf redcon:Level ; owl:disjointWith saref:State ;
    skos:prefLabel "Other level"@en ; skos:definition "A level outside State."@en .
''', file=out)
    assert validate.main(project) == 0
    assert run("modules", project) == f"CONSISTENT, UNSATISFIABLE {RED.OtherLevel}"

    # Leave one possible member. Nothing else about the subclass changes.
    module.write_text(module.read_text().replace("redcon:REDCON-4 a saref:State .", ""))
    assert validate.main(project) == 0
    assert run("modules", project) == "CONSISTENT"


@pytest.mark.parametrize(("extra", "message"), [
    ("txing:Txing owl:complementOf txing:Rig .", "unsupported"),
    ("txing:Txing owl:imports <https://example.invalid/> .", "imports"),
    ("txing:Txing a [", "invalid Turtle"),
])
def test_domain_failures(project, extra, message):
    with (project / "txing.ttl").open("a") as out:
        print(extra, file=out)
    with pytest.raises(Invalid, match=message):
        run("modules", project)


def test_globally_inconsistent_modules(project):
    with (project / "txing.ttl").open("a") as out:
        print("txing:Office a txing:Txing, txing:Rig .", file=out)
    assert run("modules", project) == "INCONSISTENT"
