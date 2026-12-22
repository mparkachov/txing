"""Read the supported repository formats without executing application code."""

import re
import tomllib
from dataclasses import dataclass
from pathlib import Path

from rdflib import Literal
from rdflib.namespace import RDF, SKOS

from vocabulary import CAP, LEVELS, RED, TXING, Profile, load


@dataclass
class Level:
    public: str
    colors: tuple[str, ...]
    call: str | None = None
    posture: str | None = None
    line: int | None = None


def vocabulary(directory: Path):
    graph, owners = load(directory)
    Profile(graph, owners).check()
    capabilities = {str(term).removeprefix(CAP) for term in graph.subjects(RDF.type, TXING.Capability)}
    if not capabilities:
        raise ValueError("capability.ttl has no capability kinds")

    def single(term, prop):
        values = list(graph.objects(term, prop))
        if prop in (SKOS.prefLabel, SKOS.altLabel):
            values = [v for v in values if isinstance(v, Literal) and (v.language or "").lower() == "en"]
        if len(values) != 1 or not str(values[0]).strip():
            raise ValueError(f"redcon.ttl expected one {prop} on {term}")
        return str(values[0])

    levels = {}
    for term in LEVELS:
        code = int(single(term, RED.code))
        if code != LEVELS[term]:
            raise ValueError(f"redcon.ttl invalid code {code} on {term}")
        levels[code] = Level(
            single(term, SKOS.altLabel),
            (single(term, RED.color), *sorted(map(str, graph.objects(term, RED.colorAlias)))),
            single(term, SKOS.prefLabel),
            single(term, RED.postureName),
        )
    return capabilities, levels


@dataclass
class Manifest:
    capabilities: set[str]
    commands: set[int]
    rules: dict[int, set[str]]
    metrics: dict[int, set[str]]
    shadows: dict[str, dict]


def unique(items, key, kind=str):
    if not isinstance(items, list) or not items or any(
        type(item) is not kind or (kind is str and not item.strip()) for item in items
    ):
        raise ValueError(f"expected a nonempty array of {kind.__name__} values for {key}")
    if len(set(items)) != len(items):
        raise ValueError(f"duplicate entry in {key}")
    return set(items)


def manifest(path: Path) -> Manifest:
    data = tomllib.loads(path.read_text(encoding="utf-8"))
    if data.get("type") != path.parent.name:
        raise ValueError(f"expected type {path.parent.name!r}, found {data.get('type')!r}")

    def rules(key):
        table = data.get(key)
        if not isinstance(table, dict) or not table:
            raise ValueError(f"missing or empty {key} table")
        result = {}
        for code, values in table.items():
            if not re.fullmatch(r"-?(0|[1-9][0-9]*)", code) or int(code) in result:
                raise ValueError(f"invalid {key} level {code!r}")
            result[int(code)] = unique(values, f"{key}.{code}")
        return result

    shadows = data.get("shadows")
    if not isinstance(shadows, dict) or not all(isinstance(s, dict) for s in shadows.values()):
        raise ValueError("expected named tables under shadows")
    return Manifest(
        unique(data.get("capabilities"), "capabilities"),
        unique(data.get("redcon_command_levels"), "redcon_command_levels", int),
        rules("redcon_rules"),
        rules("redcon_metric_rules") if "redcon_metric_rules" in data else {},
        shadows,
    )


# Consume the entire record. Searching for individual rows could skip an
# unrecognized entry and report agreement for just the remaining descriptors.
RECORD = re.compile(
    r"^const redconDescriptors:\s*Record<([\d |]+),\s*RedconDescriptor>\s*=\s*\{(.*?)^\};?\s*$",
    re.MULTILINE | re.DOTALL,
)
ROW = re.compile(r"\s*(\d+):\s*\{([^{}]+)\}(?:,|(?=\s*\Z))")
FIELD = re.compile(r"\s*(\w+):\s*'([^'\\\n]+)'(?:,|(?=\s*\Z))")


def office(path: Path):
    text = path.read_text(encoding="utf-8")
    records = list(RECORD.finditer(text))
    if len(records) != 1:
        raise ValueError("expected one literal redconDescriptors record")
    record = records[0]
    codes = unique([int(n) for n in record[1].split("|")], "Record codes", int)
    levels = {}
    pos = 0
    while record[2][pos:].strip():
        row = ROW.match(record[2], pos)
        if not row:
            raise ValueError(f"unrecognized redconDescriptors entry after codes {sorted(levels)}")
        code = int(row[1])
        line = text.count("\n", 0, record.start(2) + row.start(1)) + 1
        fields = {}
        offset = 0
        while row[2][offset:].strip():
            field = FIELD.match(row[2], offset)
            if not field or field[1] in fields:
                raise ValueError(f"invalid or repeated descriptor field at line {line}")
            fields[field[1]] = field[2]
            offset = field.end()
        if code in levels or fields.keys() != {"colorName", "postureName", "toneClass"}:
            raise ValueError(f"duplicate code or changed descriptor fields at line {line}")
        levels[code] = Level(fields["postureName"], (fields["colorName"],), line=line)
        pos = row.end()
    if not levels:
        raise ValueError("empty redconDescriptors")
    return text.count("\n", 0, record.start()) + 1, codes, levels


def section(path: Path, title: str):
    lines = path.read_text(encoding="utf-8").splitlines()
    heading = f"## {title}"
    if lines.count(heading) != 1:
        raise ValueError(f"expected exactly one {heading!r} section")
    start = lines.index(heading) + 1
    end = next((i for i in range(start, len(lines)) if lines[i].startswith("## ")), len(lines))
    return start, lines[start:end]


def readme(path: Path):
    start, lines = section(path, "Operating posture")
    header = "| Operating posture | Technical call | UI color | Public name | Meaning |"
    if lines.count(header) != 1:
        raise ValueError(f"expected one table headed {header}")
    i = lines.index(header)
    if lines[i + 1:i + 2] != ["| --- | --- | --- | --- | --- |"]:
        raise ValueError("missing operating posture table separator")
    levels = {}
    rows = lines[i + 2:]
    for offset, line in enumerate(rows):
        number = start + i + 3 + offset
        if not line.strip():
            following = next((s for s in rows[offset + 1:] if s.strip()), "")
            if following.lstrip().startswith("|"):
                raise ValueError(f"interrupted operating posture table at line {number}")
            break
        cells = [cell.strip().strip("`") for cell in line.split("|")]
        if len(cells) != 7 or cells[0] or cells[-1] or not all(cells[1:-1]):
            raise ValueError(f"invalid operating posture row at line {number}")
        _, posture, call, colors, public, _, _ = cells
        match = re.search(r"(\d+)$", call)
        if not match or int(match[1]) in levels:
            raise ValueError(f"missing or duplicate code at line {number}")
        levels[int(match[1])] = Level(
            public, tuple(c.strip() for c in colors.split("/")), call, posture, line=number,
        )
    if not levels:
        raise ValueError("empty operating posture table")
    return start + i + 1, levels


def inventory(path: Path, title: str):
    start, lines = section(path, title)
    bullets = [i for i, line in enumerate(lines) if line.startswith("- ")]
    if not bullets:
        raise ValueError(f"no inventory under {title!r}")
    first, last = bullets[0], bullets[-1]
    if (first and lines[first - 1].strip()) or (last + 1 < len(lines) and lines[last + 1].strip()):
        raise ValueError(f"expected a contiguous inventory block under {title!r}")
    entries = {}
    for i in range(first, last + 1):
        match = re.fullmatch(r"- `([\w-]+)`: (`[\w-]+`(?:, `[\w-]+`)*)", lines[i])
        number = start + i + 1
        if not match or match[1] in entries:
            raise ValueError(f"invalid or duplicate inventory row at line {number}")
        entries[match[1]] = (number, unique(re.findall(r"`([^`]+)`", match[2]), match[1]))
    # Non-device types in shared/aws/python/src/aws/type_catalog.py.
    for name in ("town", "raspi", "cloud", "local"):
        entries.pop(name, None)
    return start, entries
