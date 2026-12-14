# Ontology for AI-assisted development

[Implementation milestone](https://github.com/mparkachov/txing/milestone/19)

The PoC gives developers and coding agents a common vocabulary for txing.
Its definitions are **advisory**. Existing contracts govern behavior. When
the graph, a guide and the running code describe different things, the
reviewer shows the evidence and a developer decides which source to change.
Adopting the vocabulary as authoritative requires a separate decision.

## Knowledge boundary

The ontology lives in Git as three Turtle modules. Each answers a different
question about the same system.

| Module under `ontology/` | Imports | Questions it answers |
| --- | --- | --- |
| `core.ttl` | None | How do a Thing and its type differ? What are devices, rigs, lifecycle, availability, command intent, reported state and named shadows? |
| `capabilities.ttl` | Core | Which capability kinds exist? How does a declaration relate to availability, dependencies, shadow ownership and presentation in Office? |
| `redcon.ttl` | Core and capabilities | What does each readiness level mean? How do prerequisites, commands, transitions, reports and convergence relate? |

Use OWL 2 for axioms and SKOS for terminology. Resolve module IRIs locally.
Keep links to [SAREF](https://saref.etsi.org/core/v4.1.1/) for compatible
state, state value and command concepts. External references require no
network retrieval during validation.

Each public term has one owning module, a stable IRI under
`https://txing.dev/ontology/`, an English preferred label and a definition.
Use alternative labels for synonyms, scope notes for qualifications and
source references for traceability. Preserve identifiers such as
`https://txing.dev/ontology/redcon#R4` and
`https://txing.dev/ontology/capability/agent` across file reorganizations.
Future guides can link to the owning Turtle file and quote the term IRI.
This keeps the reference meaningful across line changes and label edits.

Fixed vocabulary values may be individuals. The initial capability kinds are
`sparkplug`, `ble`, `thread`, `sqs`, `power`, `board`, `mcp`, `mavlink`,
`video`, `weather`, `simulation`, `agent` and `ecs`. Device and rig types,
assignments, per-type rules and transitions, Thing IDs, deployment parameters
and observations stay in their owning sources. The audit reads these facts
temporarily. It never maintains a second catalog or queries live AWS state.

## Distinctions the graph must preserve

**Readiness.** The four distinct REDCON values retain the technical names,
postures, public names and colors from the [operating posture table](../README.md#operating-posture).
Lower numbers mean greater readiness. For live reports, targets 1 through 3
are met by a reported code less than or equal to the target. Target 4
requires exactly 4. A death message establishes unavailability even when
its payload contains 4. A request alone establishes no reported level.
See the [lifecycle contract](sparkplug-lifecycle.md) and
[Office target comparison](../office/src/sparkplug-model.ts).

**Transitions.** Reported levels can skip intermediates. Command permission
and the prerequisites for reporting a level are separate relations.
For example, the [virtual quad manifest](../devices/virtual-quad/manifest.toml)
permits commands for 1 and 4 while its [session state](../devices/virtual-quad/lambda/internal/session/state.go)
can report all four. Keep that example in audit tests. Avoid generalizing
the behavior of any one controller to all devices.

**Capability evidence.** A type can declare a capability that never
participates in a readiness rule. A capability binding associates a
capability kind with its owner and has at most one corresponding named
shadow. The [device catalog](../shared/aws/python/src/aws/device_catalog.py)
currently requires a same-named shadow contract for every declared device
capability. That stronger requirement belongs to the catalog audit.

**Presentation.** Office represents Sparkplug availability through the
REDCON indicator. A reported `agent` capability describes eligibility.
The [agent contract](contracts/agent-shadow.md#device-and-office-boundaries)
also requires evidence of a verified run for a running badge. Simulation
depends on session freshness. These distinctions keep a reported Boolean,
shadow content and [displayed state](components/office.md) separate.

## Validation and reasoning

The proposed Just module uses an isolated Python 3.12+ project under
`ontology/` with a tracked `uv` lockfile. Only development tooling consumes
the graph. A fresh checkout needs no Java, database or device environment.
Keep shapes, competency queries and test fixtures separate from the three
domain modules.

| Interface | Meaning of the result |
| --- | --- |
| `just ontology::check` | The local graph passes the documented validation rules. Invalid or unevaluated required checks return a nonzero status. |
| `just ontology::test` | Regression fixtures exercise both valid cases and deliberate violations, including audit extraction failures. |
| `just ontology::audit` | The report identifies agreement, discrepancies and gaps in coverage across working-tree sources. Discrepancies are advisory. Incomplete extraction or execution failure returns a nonzero status. |
| `just ontology::reason` | A separate experiment reports global consistency and satisfiability of named classes, or states why a verdict was unavailable. |

RDFLib parses each module separately to retain ownership and diagnose
broken references before merging. Validate the expected modules, imports,
unique identifiers and annotations. Validate the shapes with Meta-SHACL
and the merged graph with [pySHACL](https://github.com/RDFLib/pySHACL).
Check expected targets explicitly so missing terms cannot yield an empty
success. Use SPARQL competency tests for cross-term invariants such as
the complete 16-pair target relation, including the seven positive pairs.

Bound the required logical checks to the documented forms of enumeration,
disjointness, functional properties and cardinality restrictions used in
the modules. Report unsupported logical forms. Reject catalog assertions
even when they are syntactically valid RDF. Identify the module, term IRI
where available, rule and explanation for each failure. Test a fifth level,
duplicate codes, missing definitions, broken references, erroneous target
pairs, missing validation targets and accidental device facts.

The separate trial evaluates [pyHermiT](https://pypi.org/project/pyHermiT/)
and [pyowl-core](https://pypi.org/project/pyowl-core/) as optional dependencies.
Exercise the real modules and controlled contradictions. For example, a
subclass requiring two distinct shadows while inheriting a maximum of one
can be empty in an otherwise consistent ontology. Compare this with a
fixture asserting a member of that subclass. Include indirect disjointness
through inheritance. Distinguish unsupported input, timeouts and unknown
results from success. Record platform, installation, elapsed time,
diagnostic quality and added detections over the required checks. Keep
the experiment independent even if a candidate cannot load the graph.

## Review across sources

The deterministic audit compares structured facts from the working tree.
Report a stable finding ID, affected term, source locations and both claims.
Report unreadable sections or changed formats as gaps in coverage.

| Source | Comparison |
| --- | --- |
| Device manifests | Known capabilities, valid level codes, declared prerequisites and same-named shadow contracts. Check command targets and report rules independently. |
| [Office descriptors](../office/src/sparkplug-model.ts) | Level codes, public names and colors. |
| [Root README](../README.md#operating-posture) | Technical calls, postures, public names and colors, accounting for declared aliases such as amber. |
| [Docs index](README.md#current-named-shadow-capabilities) and [development guide](development.md#current-named-shadows) | Missing, unexpected or divergent device capability inventories against manifests. Keep town and rig entries outside the device comparison. |

Root agent guidance routes ordinary work to the relevant modules.
`ontology/AGENTS.md` governs term reuse, stable identifiers, scope,
source evidence and regression tests for new constraints. An explicitly
invoked repository skill, `$ontology-audit`, handles read-only semantic
review. It combines the deterministic results with evidence from active
guides, implementation and tests. Routine authoring needs no separate skill.

Classify findings as contradictions, undocumented knowledge, missing
concepts or relationships, ambiguous terminology or contextual exceptions.
For each, give the term IRI or nearest relevant term, evidence at specific
locations, scope, explanation and decision for the developer. Include
unreviewed areas. For example, check the recovery wording in the
[rig guide](components/rig.md) against [TBot prerequisites](../devices/tbot/manifest.toml)
and the [MAVLink contract](contracts/board-mavlink.md) before treating MCP
and MAVLink as interchangeable.

## Adoption

Evaluate the initial report on a recorded repository revision, including
any working-tree differences. Preserve unresolved findings, coverage limits,
reasoner evidence and a recommendation on terminology authority in the
assessment Issue. Developers decide corrections separately. The PoC leaves
existing domain guides, deployed behavior and configuration intact. It
requires no deployment. Replacing duplicate definitions with references
is the first follow-up after the vocabulary has been reviewed.
