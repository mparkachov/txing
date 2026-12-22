"""Exercise the audit on disposable sources independent of current documentation drift."""

import shutil
import socket

import pytest

import audit
from paths import ONTOLOGY

MANIFEST = "devices/virtual-quad/manifest.toml"
OFFICE = "office/src/sparkplug-model.ts"
INDEX = "docs/README.md"
GUIDE = "docs/development.md"
LEVELS = [
    ("Full readiness", "Hot Rig", "Red"),
    ("Operational readiness", "Ember Watch", "Orange"),
    ("Reduced readiness", "Torch-Up", "Yellow"),
    ("Minimum readiness", "Cold Camp", "Green"),
]


@pytest.fixture
def tree(tmp_path):
    def write(name, text):
        path = tmp_path / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    for path in ONTOLOGY.glob("*.ttl"):
        write("ontology/" + path.name, path.read_text())
    write(MANIFEST, '''type = "virtual-quad"
capabilities = ["sparkplug", "simulation"]
redcon_command_levels = [4, 1]
[redcon_rules]
4 = ["sparkplug"]
3 = ["sparkplug"]
2 = ["sparkplug", "simulation"]
1 = ["sparkplug", "simulation"]
[redcon_metric_rules]
1 = ["metricFlag"]
[shadows.sparkplug]
schema = "sparkplug.schema.json"
default = "sparkplug.json"
[shadows.simulation]
schema = "simulation.schema.json"
default = "simulation.json"
''')
    for name in ("simulation", "sparkplug"):
        write(f"devices/virtual-quad/{name}.schema.json", "{}")
        write(f"devices/virtual-quad/{name}.json", "{}")

    office = "const redconDescriptors: Record<1 | 2 | 3 | 4, RedconDescriptor> = {\n"
    readme = ("## Operating posture\n\n| Operating posture | Technical call | UI color | Public name | Meaning |\n"
              "| --- | --- | --- | --- | --- |\n")
    for code, (posture, public, color) in enumerate(LEVELS, 1):
        office += (f"  {code}: {{\n    colorName: '{color}',\n    postureName: '{public}',\n"
                   f"    toneClass: 'style-{code}',\n  }},\n")
        readme += f"| {posture} | `REDCON-{code}` | {color} | `{public}` | Example |\n"
    write(OFFICE, office + "}\n")
    write("README.md", readme.replace("Orange", "Orange / Amber") + "\n## Next\n")
    for path, title in [(INDEX, "Current Named-Shadow Capabilities"), (GUIDE, "Current Named Shadows")]:
        write(path, f"## {title}\n\nCurrent capabilities:\n\n"
              "- `town`: `sparkplug`\n- `raspi`: `sparkplug`\n- `cloud`: `sparkplug`\n- `local`: `sparkplug`\n"
              "- `virtual-quad`: `simulation`, `sparkplug`\n\n## Other\n- `unrelated`: `ignored`\n")
    return tmp_path


def change(tree, name, old, new):
    path = tree / name
    before = path.read_text()
    assert old in before
    path.write_text(before.replace(old, new, 1))


def run(tree, capsys, status=0):
    result = audit.main(tree)
    output = capsys.readouterr()
    report = output.out + output.err
    assert result == status, report
    assert "Traceback" not in report
    return report


def test_clean_read_only(tree, capsys, monkeypatch):
    change(tree, OFFICE, "'Orange'", "'Amber'")
    monkeypatch.setattr(socket.socket, "connect", lambda *a: pytest.fail("network access"))

    def snapshot():
        return {p: p.read_bytes() for p in tree.rglob("*") if p.is_file()}

    original = snapshot()
    report = run(tree, capsys)
    assert "CLEAN" in report and "13 capabilities" in report
    assert "virtual-quad" in report and "commands [1, 4]" in report and "reports [1, 2, 3, 4]" in report
    assert all(path in report for path in [MANIFEST, OFFICE, "README.md", INDEX, GUIDE])
    assert snapshot() == original


@pytest.mark.parametrize(("name", "old", "new", "finding", "claims"), [
    (MANIFEST, '"simulation"]', '"invented"]', 'manifest.capability', ("invented", "Capability")),
    (MANIFEST, "[4, 1]", "[4, 5]", "manifest.command", ("5", "1, 2, 3, 4")),
    (MANIFEST, "3 = ", "7 = ", "manifest.report", ("7", "1, 2, 3, 4")),
    (MANIFEST, '1 = ["metricFlag"]', '8 = ["metricFlag"]', "manifest.metric", ("8", "requiresMetric")),
    (MANIFEST, '4 = ["sparkplug"]', '4 = ["agent"]', "manifest.prerequisite", ("agent", "simulation")),
    (MANIFEST, "[shadows.simulation]", "[shadows.other]", "manifest.shadow", ("simulation", "other")),
    (MANIFEST, 'default = "sparkplug.json"', '', "manifest.shadow", ("default", "missing")),
    (MANIFEST, 'schema = "sparkplug.schema.json"', 'schema = "gone.json"', "manifest.shadow", ("schema", "gone.json")),
    (OFFICE, "1 | 2 | 3 | 4", "1 | 2 | 4", "office.code.record", ("1, 2, 4", "1, 2, 3, 4")),
    (OFFICE, "1: {", "7: {", "office.code", ("7", "1, 2, 3, 4")),
    (OFFICE, "Hot Rig", "Hot Unit", "office.public", ("Hot Rig", "Hot Unit")),
    (OFFICE, "Yellow", "Black", "office.color", ("Yellow", "Black")),
    ("README.md", "REDCON-1", "REDCON 1", "readme.call", ("REDCON-1", "REDCON 1")),
    ("README.md", "REDCON-2", "REDCON-7", "readme.code", ("7", "1, 2, 3, 4")),
    ("README.md", "Reduced readiness", "Booting", "readme.posture", ("Reduced readiness", "Booting")),
    ("README.md", "Hot Rig", "Hot Unit", "readme.public", ("Hot Rig", "Hot Unit")),
    ("README.md", "Orange / Amber", "Orange / Purple", "readme.color", ("Purple", "Amber")),
    (INDEX, "`simulation`, `sparkplug`", "`video`", "inventory.divergent", ("video", "simulation")),
    (GUIDE, "`virtual-quad`", "`obsolete`", "inventory.unexpected", ("obsolete", "no manifest")),
    (INDEX, "- `virtual-quad`: `simulation`, `sparkplug`", "", "inventory.missing", ("virtual-quad", "missing")),
])
def test_advisory(tree, capsys, name, old, new, finding, claims):
    change(tree, name, old, new)
    report = run(tree, capsys)
    assert report == run(tree, capsys)
    assert "ADVISORY" in report and "CLEAN" not in report
    evidence = report.split(f"[{finding}", 1)[1].splitlines()[:3]
    assert "] https://txing.dev/ontology/" in evidence[0]
    assert name in evidence[1] and all(value in "\n".join(evidence) for value in claims)
    if name in (INDEX, GUIDE):
        assert "devices/" in evidence[2] and "manifest.toml" in evidence[2]
    elif finding == "manifest.prerequisite":
        assert MANIFEST + "#capabilities" in evidence[2]
    else:
        assert "ontology/" in evidence[2]


def test_current_vocabulary_and_stable_finding_identity(tree, capsys):
    change(tree, "ontology/redcon.ttl", 'skos:altLabel "Hot Rig"@en', 'skos:altLabel "New name"@en')
    first = run(tree, capsys)
    change(tree, OFFICE, "const redcon", "\n\nconst redcon")
    second = run(tree, capsys)
    for report in (first, second):
        for key in ("office", "readme"):
            assert f"[{key}.public.1] https://txing.dev/ontology/redcon/REDCON-1" in report
        assert "New name" in report and "Hot Rig" in report
    assert f"{OFFICE}:2 " in first and f"{OFFICE}:4 " in second


def test_capability_class_and_keys_have_different_owners(tree, capsys):
    change(tree, MANIFEST, '"simulation"]', '"invented"]')
    report = run(tree, capsys)
    assert "[manifest.capability.virtual-quad] https://txing.dev/ontology/Capability" in report
    assert "ontology/capability.ttl" in report
    assert "ontology/capabilities.ttl" not in report


def test_english_labels_and_new_color_alias(tree, capsys):
    change(tree, "ontology/redcon.ttl", '"Hot Rig"@en', '"Hot Rig"@en, "Chaud"@fr')
    change(tree, "ontology/redcon.ttl", 'redcon:color "Red"', 'redcon:color "Red" ; redcon:colorAlias "Scarlet"')
    change(tree, OFFICE, "'Red'", "'Scarlet'")
    assert "CLEAN" in run(tree, capsys)


@pytest.mark.parametrize(("name", "old", "new"), [
    (MANIFEST, "[4, 1]", "[true, 1]"),
    (MANIFEST, "[redcon_rules]", "[reporting]"),
    (MANIFEST, "capabilities =", "capabilities = ["),
    (OFFICE, "redconDescriptors", "newDescriptors"),
    (OFFICE, "postureName", "displayName"),
    (OFFICE, "2: {", "two: {"),
    (OFFICE, "2: {", "1: {"),
    (OFFICE, "},\n  2: {", "}\n  2: {"),
    (OFFICE, "'Red',", "'Red'"),
    ("README.md", "Technical call", "Code"),
    ("README.md", "| Operational readiness", "Operational readiness"),
    ("README.md", "| Operational readiness", "\n| Operational readiness"),
    (INDEX, "Named-Shadow Capabilities", "Capabilities"),
    (INDEX, "`town`", "`virtual-quad`"),
    (GUIDE, "- `virtual-quad`:", "* virtual-quad ="),
    ("ontology/redcon.ttl", 'redcon:color "Red"', 'redcon:color "Red" , "Pink"'),
    ("ontology/redcon.ttl", "redcon:code 2", "redcon:code 1"),
    ("ontology/txing.ttl", "<lifecycle.ttl>, ", ""),
    ("ontology/aws.ttl", "txing:TechnicalRepresentation", "txing:Undefined"),
    ("ontology/capability.ttl", "aws:NamedShadow", "aws:UnknownShadow"),
    ("ontology/lifecycle.ttl", "capability:sparkplug", "capability:missing"),
])
def test_incomplete(tree, capsys, name, old, new):
    change(tree, name, old, new)
    report = run(tree, capsys, 2)
    assert "INCOMPLETE" in report and "CLEAN" not in report and name in report


def test_unreadable_source_keeps_independent_findings(tree, capsys):
    (tree / GUIDE).unlink()
    change(tree, OFFICE, "Green", "Grey")
    report = run(tree, capsys, 2)
    assert GUIDE in report and "office.color" in report and "INCOMPLETE" in report


def test_no_catalog_is_not_a_pass(tree, capsys):
    shutil.rmtree(tree / "devices")
    report = run(tree, capsys, 2)
    assert "INCOMPLETE" in report and "inventory.unexpected" not in report


def test_failed_manifest_does_not_imply_a_missing_device(tree, capsys):
    change(tree, MANIFEST, "type =", "renamed_type =")
    report = run(tree, capsys, 2)
    assert MANIFEST in report and "[inventory." not in report
