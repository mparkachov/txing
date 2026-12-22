"""Compare structured working-tree facts. Only incomplete coverage fails the run."""

from contextlib import contextmanager
from pathlib import Path

import audit_sources as sources
from paths import REPO
from vocabulary import CAP, RED, TXING

OFFICE = "office/src/sparkplug-model.ts"
INVENTORIES = {
    "index": ("docs/README.md", "Current Named-Shadow Capabilities"),
    "development": ("docs/development.md", "Current Named Shadows"),
}


class Report:
    def __init__(self):
        self.findings = []
        self.errors = []

    @contextmanager
    def source(self, path):
        try:
            yield
        except (ValueError, OSError) as exc:
            self.errors.append(f"{path}: {exc}")

    def finding(self, key, term, left, right):
        self.findings.append(f"[{key}] {term}\n  {left}\n  {right}")

    def finish(self):
        for finding in self.findings:
            print(finding)
        for error in self.errors:
            print(f"INCOMPLETE {error}")
        status = "INCOMPLETE" if self.errors else "ADVISORY" if self.findings else "CLEAN"
        print(f"{status} — advisory findings {len(self.findings)}, coverage errors {len(self.errors)}")
        return 2 if self.errors else 0


def compare_manifest(report, path, manifest, capabilities, levels):
    device = path.parent.name
    file = f"devices/{device}/manifest.toml"
    declared = manifest.capabilities
    print(f"{file} — {len(declared)} capabilities, {len(manifest.shadows)} shadows, "
          f"commands {sorted(manifest.commands)}, reports {sorted(manifest.rules)}, "
          f"metric rules {sorted(manifest.metrics)}")
    if declared - capabilities:
        report.finding(f"manifest.capability.{device}", TXING.Capability,
                       f"{file}#capabilities unknown {sorted(declared - capabilities)}",
                       f"ontology/capability.ttl kinds of txing:Capability {sorted(capabilities)}")
    for rule, key, codes, term in [
        ("command", "redcon_command_levels", manifest.commands, RED.commandableLevel),
        ("report", "redcon_rules", manifest.rules, RED.Level),
        ("metric", "redcon_metric_rules", manifest.metrics, RED.requiresMetric),
    ]:
        if set(codes) - levels.keys():
            report.finding(f"manifest.{rule}.{device}", term,
                           f"{file}#{key} codes {sorted(codes)}",
                           f"ontology/redcon.ttl redcon:Level codes {sorted(levels)}")
    for code, required in sorted(manifest.rules.items()):
        if required - declared:
            report.finding(f"manifest.prerequisite.{device}.{code}", RED.requires,
                           f"{file}#redcon_rules.{code} undeclared {sorted(required - declared)}",
                           f"{file}#capabilities declared {sorted(declared)}")

    if declared != manifest.shadows.keys():
        report.finding(f"manifest.shadow.{device}", CAP.shadow,
                       f"{file}#shadows mapped {sorted(manifest.shadows)}",
                       f"{file}#capabilities declared {sorted(declared)} (ontology/capability.ttl capability:shadow)")
    for name, contract in sorted(manifest.shadows.items()):
        for key in ("schema", "default"):
            value = contract.get(key)
            if isinstance(value, str) and value.strip():
                target = (path.parent / value).resolve()
                if target.is_relative_to(path.parents[2]) and target.is_file():
                    continue
            report.finding(f"manifest.shadow.{device}.{name}.{key}", CAP.shadow,
                           f"{file}#shadows.{name}.{key} missing or invalid file {value!r}",
                           f"ontology/capability.ttl capability:shadow catalog requires a local {key} file")


def compare_codes(report, key, location, codes, levels):
    if set(codes) != levels.keys():
        report.finding(key, RED.Level, f"{location} codes {sorted(codes)}",
                       f"ontology/redcon.ttl redcon:Level codes {sorted(levels)}")


def compare_levels(report, source, path, line, rows, levels):
    fields = "public names and colors" if source == "office" else "calls, postures, public names and colors"
    print(f"{path}:{line} — levels {sorted(rows)}, {fields}")
    compare_codes(report, f"{source}.code", f"{path}:{line}", rows, levels)
    for code in sorted(rows.keys() & levels.keys()):
        row, expected = rows[code], levels[code]
        location = f"{path}:{row.line}"
        term = RED[f"REDCON-{code}"]
        reference = f"ontology/redcon.ttl redcon:{term.removeprefix(RED)}"
        for field in ("call", "posture", "public"):
            actual = getattr(row, field)
            value = getattr(expected, field)
            if actual is not None and actual != value:
                report.finding(f"{source}.{field}.{code}", term,
                               f"{location} {field} {actual!r}",
                               f"{reference} {field} {value!r}")
        if not set(row.colors).issubset(expected.colors):
            report.finding(f"{source}.color.{code}", term,
                           f"{location} color {' / '.join(row.colors)}",
                           f"{reference} color {' / '.join(expected.colors)}")


def compare_inventory(report, key, path, heading, entries, devices):
    matches = 0
    for device in sorted(entries.keys() | devices.keys()):
        location = f"devices/{device}/manifest.toml"
        if device not in devices:
            line, claimed = entries[device]
            report.finding(f"inventory.unexpected.{key}.{device}", CAP.declares,
                           f"{path}:{line} {device} {sorted(claimed)}", f"{location} no manifest")
            continue
        manifest = devices[device]
        if manifest is None:
            # A failed read is already a coverage error. Absence is a different claim.
            continue
        declared = manifest.capabilities
        evidence = f"{location}#capabilities {sorted(declared)}"
        if device not in entries:
            report.finding(f"inventory.missing.{key}.{device}", CAP.declares,
                           f"{path}:{heading} missing {device}", evidence)
        else:
            line, claimed = entries[device]
            if claimed != declared:
                report.finding(f"inventory.divergent.{key}.{device}", CAP.declares,
                               f"{path}:{line} {device} {sorted(claimed)}", evidence)
            else:
                matches += 1
    print(f"{path}:{heading} — device rows {len(entries)}, matching manifests {matches}")


def main(root: Path = REPO):
    report = Report()
    try:
        capabilities, levels = sources.vocabulary(root / "ontology")
    except (ValueError, OSError) as exc:
        report.errors.append(f"ontology/{exc}")
        return report.finish()
    print(f"Local vocabulary — {len(capabilities)} capabilities, REDCON codes {sorted(levels)}")

    devices = {}
    with report.source("devices/*/manifest.toml"):
        paths = sorted(root.joinpath("devices").glob("*/manifest.toml"))
        if not paths:
            raise ValueError("no device manifests found")
        for path in paths:
            devices[path.parent.name] = None
            with report.source(path.relative_to(root)):
                manifest = sources.manifest(path)
                devices[path.parent.name] = manifest
                compare_manifest(report, path, manifest, capabilities, levels)

    with report.source(OFFICE):
        line, codes, rows = sources.office(root / OFFICE)
        compare_codes(report, "office.code.record", f"{OFFICE}:{line} Record", codes, levels)
        compare_levels(report, "office", OFFICE, line, rows, levels)
    with report.source("README.md"):
        line, rows = sources.readme(root / "README.md")
        compare_levels(report, "readme", "README.md", line, rows, levels)
    for key, (path, title) in INVENTORIES.items():
        with report.source(path):
            heading, entries = sources.inventory(root / path, title)
            if devices:
                compare_inventory(report, key, path, heading, entries, devices)
    return report.finish()


if __name__ == "__main__":
    raise SystemExit(main())
