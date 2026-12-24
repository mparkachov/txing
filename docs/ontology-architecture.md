# Ontology for AI-assisted development

[Implementation milestone](https://github.com/mparkachov/txing/milestone/19)

The PoC gives developers and coding agents a common vocabulary for txing.
Its definitions are **advisory**. Existing contracts govern behavior. When
the graph, a guide and the running code describe different things, the
reviewer shows the evidence and a developer decides which source to change.
Adopting the vocabulary as authoritative requires a separate decision.

## Knowledge boundary

Coding agents are the primary audience. The single local entry point is
[txing.ttl](../ontology/txing.ttl). Its ontology IRI is
`https://txing.dev/ontology`. It imports the four other modules by relative
filename. Each contributes definitions to the same graph and can refer to
any other module in that graph. Only the entry point declares imports.

| Prefix and file | Definitions |
| --- | --- |
| [txing:](../ontology/txing.ttl) | Shared concepts including towns, rigs, txings, links, Office, Witness, command intent and reported state |
| [aws:](../ontology/aws.ttl) | Accounts, infrastructure, hosting, IoT registry entries and named shadows |
| [capability:](../ontology/capability.ttl) | Capability kinds, bindings, declarations, dependencies and Office evidence |
| [lifecycle:](../ontology/lifecycle.ttl) | Sparkplug roles, message types, availability and shadow projection |
| [redcon:](../ontology/redcon.ttl) | Readiness levels, reporting rules, commands, transitions and convergence |

Keep [ontology/](../ontology/) limited to Turtle files, its
[naming guide](../ontology/AGENTS.md) and [justfile](../ontology/justfile).
Only the top-level Turtle modules form
the domain graph. Load `shapes/` for validation, `tests/cases/` for
competency tests and `tests/reason/` for isolated OWL DL controls separately.
Keep [chapter graph settings](#ontology-visualization) in the publishing recipe.
The [development tools](../tools/ontology/) read these sources in place.
Keep Python code, dependencies, regression tests and standalone SPARQL
queries with the tools. Write generated output outside `ontology/`.

Use OWL 2 for axioms and SKOS for terminology. Resolve module IRIs locally.
Keep links to [SAREF](https://saref.etsi.org/core/v4.1.1/) for compatible
state, state value and command concepts. External references require no
network retrieval during validation.

Each public term has one owning module, a stable IRI under
`https://txing.dev/ontology/`, an English preferred label and a definition.
Use alternative labels for synonyms, scope notes for qualifications and
source references for traceability.
Guides can link to the owning Turtle file and quote the term IRI.
This keeps the reference meaningful across line changes and label edits.

Fixed vocabulary values may be individuals. The initial capability kinds are
`sparkplug`, `ble`, `thread`, `sqs`, `power`, `board`, `mcp`, `mavlink`,
`video`, `weather`, `simulation`, `agent` and `ecs`. Device and rig types,
assignments, per-type rules and transitions, Thing IDs, deployment parameters
and observations stay in their owning sources. The audit reads these facts
temporarily. It never maintains a second catalog or queries live AWS state.

### Slash IRIs and file ownership

[Decision #228](https://github.com/mparkachov/txing/issues/228) adopts slash
IRIs and strict namespace-to-file ownership for public txing terms. Append
`/` and one case-sensitive local name to the owning module's ontology IRI.
The [prefix table](../ontology/AGENTS.md#find-a-definition) gives the base
for each module. The root prefix `txing:` expands to `https://txing.dev/ontology/`.
Domain prefixes add one segment, as in `https://txing.dev/ontology/capability/`.

Declare each term exactly once in `ontology/<prefix>.ttl` on a line starting
with `prefix:LocalName a `. Other modules can reference it using the same
spelling. For example, `txing.ttl` owns `txing:Capability` and
`capability.ttl` owns `capability:agent`. The [loader](../tools/ontology/vocabulary.py)
checks each file before merging its triples. Moving a declaration to another
file with its IRI unchanged fails validation even if the merged graph is identical.

From a clean checkout, a coding agent must be able to find one declaration
and its definition with one local search per example. Use the prefix as the
filename stem, for example `rg -n -A 6 '^lifecycle:NDEATH a ' ontology/lifecycle.ttl`.
The [discovery tests](../tools/ontology/tests/test_validation.py) check the
declaration, owner and expanded IRI. Reading the source requires no generated
viewer, network access, database, query engine or reasoner.

| Starting point | Search for | Public IRI |
| --- | --- | --- |
| `Txing` | `txing:Txing` | `https://txing.dev/ontology/Txing` |
| `capability.agent` | `capability:agent` | `https://txing.dev/ontology/capability/agent` |
| `REDCON-2` | `redcon:REDCON-2` | `https://txing.dev/ontology/redcon/REDCON-2` |
| `NDEATH` | `lifecycle:NDEATH` | `https://txing.dev/ontology/lifecycle/NDEATH` |

Both `…/capability#agent` and `…/capability/agent` allow the same local
lookup with an explicit prefix. The difference matters for web links. A
browser requests the shared document for a hash IRI, leaving the fragment
on the client. A slash IRI sends the full term path to the server.
See [W3C guidance on hash and 303 URIs](https://www.w3.org/TR/cooluris/).
Local discovery works independently of publication.

### Turtle-first publication

[Decision #232](https://github.com/mparkachov/txing/issues/232) gives
browsers and RDF clients the same response, regardless of `Accept`. In the
generated Pages site, requesting an ontology or term IRI returns **303 See
Other** with the location of the document that declares it. Use the original
IRI in RDF and queries. Use the document URL to fetch the source directly.
The [architecture guide](components/www.md#architecture-guide) and its
graphs have separate URLs.

| Request path on `txing.dev` | Response |
| --- | --- |
| `/ontology`, `/ontology/Capability` | 303 to `/ontology/txing.ttl` |
| `/ontology/capability`, `/ontology/capability/agent` | 303 to `/ontology/capability.ttl` |
| `/ontology/redcon/DCMD.redcon` | 303 to `/ontology/redcon.ttl` |
| `/ontology/shapes/CapabilityBinding` | 303 to `/ontology/shapes/capability.ttl` |
| `/ontology/redcon.ttl` | 200 with the original Turtle bytes |
| `/ontology/redcon/REDCON-99` | 404 |
| `/docs/military-readiness/` | HTML chapter with a link to the readiness graph |

The [publisher](../tools/www/publish_ontology.py) uses the same RDFLib
loader and owner map as validation. It generates an exact, case-sensitive
`_redirects` entry for each declared public IRI. Namespace prefixes ending
in `/`, external vocabulary, blank nodes and test fixtures receive no
routes. The build rejects missing sources, conflicting ownership, redirects
that hide documents and rules beyond the
[Pages limits](https://developers.cloudflare.com/pages/configuration/redirects/).

The [header rule](../www/_headers) serves Turtle as
[`text/turtle; charset=utf-8`](https://www.w3.org/TR/turtle/#sec-mediaType).
The entry document and its imports stay together under `/ontology/`, so
clients can resolve the four relative filenames against the final document
URL. SHACL documents stay outside the OWL import graph. The publisher reads
only shape files linked from domain modules through relative `dcterms:source`
or `rdfs:seeAlso` references, such as the [capability shape](../ontology/shapes/capability.ttl).
Each named `sh:NodeShape` or `sh:PropertyShape` declared directly under
`https://txing.dev/ontology/shapes/` gets a 303 to its declaring file.
Shape IRIs are case-sensitive and must have a single owner. Anonymous shapes
and external IRIs receive no routes. The internal validation shapes in
`ontology/shapes/vocabulary.ttl` remain unpublished.

Relative `dcterms:source` and `rdfs:seeAlso` references to repository
files get exact 302 redirects to the corresponding GitHub paths on `main`.
Several references can share one path. For example, `../README.md#hierarchy`
and `../README.md#operating-posture` both request `/README.md`. The
destination omits a fragment so the client [retains the original
fragment](https://www.rfc-editor.org/rfc/rfc9110.html#section-10.2.2).
The guide's chapter paths stay independent of these source links.

### Compatibility with the previous draft

Reordering definitions within a module or editing labels preserves identity.
Changing the namespace or local name requires a developer-approved IRI
migration. Update Turtle references, SHACL shapes, SPARQL queries, competency
cases, tools and guidance together. Review external links and saved queries
separately. The ontology provides no automatic aliases for former IRIs.

Of the 96 public terms in [the previous draft](https://github.com/mparkachov/txing/commit/8932c4755de55449c574aae60493bd55deb4dc34),
33 retained their IRIs and 63 changed. The table uses paths relative to
`https://txing.dev/ontology/`. Keep the old local name unless a rename is shown.

| Previous path | Destination |
| --- | --- |
| `core#` | The 16 shared terms use `txing:`. The 14 lifecycle values and properties use `lifecycle:`. The three AWS terms are `aws:IoTThing` (formerly `AwsIoTThing`), `aws:NamedShadow` and `aws:shadowOf`. |
| `redcon#` | `REDCON` becomes `txing:REDCON`. The other 27 terms use `redcon:`, with `level` renamed to `ruleLevel`. The class remains `redcon:Level`. |
| `capability/` | `Capability` becomes `txing:Capability` and `CapabilityBinding` becomes `capability:Binding`. The remaining 33 IRIs are unchanged. |

## Distinctions the graph must preserve

**Readiness.** REDCON stands for readiness condition. The four names
`REDCON-1` through `REDCON-4` and their ordering follow
[U.S. Army FM 71-1, Appendix E, Figure E-1](https://www.globalsecurity.org/military/library/policy/army/fm/71-1/711apxef.htm).
The manual describes REDCON-1.5 as a variant. It is outside the txing
enumeration. The [operating posture decision](../README.md#operating-posture)
adopts the concept of readiness without claiming formal compliance or NATO
standardization. A reported level describes current capabilities. It carries
no estimate or guarantee of time to readiness. REDCON-3 can persist during
normal operation, so a report alone cannot establish that a device is booting.

Use the hyphenated name as the final IRI path segment and as both the English
`skos:prefLabel` and `rdfs:label`. For example, `redcon:REDCON-1` has the
label `REDCON-1` and integer `redcon:code` 1. The [naming test](../ontology/tests/cases/redcon-names.ttl)
checks all four mappings. Update any external queries using the former
draft fragments `#R1` through `#R4` to the corresponding new IRIs.

The same test checks the txing posture (`redcon:postureName`) for each code.
The public name (`skos:altLabel`) and color (`redcon:color`) remain separate.
For REDCON-1 the posture is Full readiness, the public name is Hot Rig
and the color is Red. [Office](../office/src/sparkplug-model.ts) currently
formats the same code as `REDCON 1`. The two spellings identify the same level.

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
capability kind with its owner and has exactly one named shadow with the
same case-sensitive key as the capability. The [device catalog](../shared/aws/python/src/aws/device_catalog.py)
currently requires a same-named shadow contract for every declared device
capability. The audit checks the catalog contract separately.

**Presentation.** Office represents Sparkplug availability through the
REDCON indicator. A reported `agent` capability describes eligibility.
The [agent contract](contracts/agent-shadow.md#device-and-office-boundaries)
also requires evidence of a verified run for a running badge. Simulation
depends on session freshness. These distinctions keep a reported Boolean,
shadow content and [displayed state](components/office.md) separate.

## Validation and reasoning

Run `just ontology::check`, `just ontology::test` and `just ontology::audit` from the repository root.
All three use `uv run --locked` in the isolated [Python 3.15+ project](../tools/ontology/pyproject.toml).
The first run installs dependencies from [uv.lock](../tools/ontology/uv.lock).
Subsequent runs can use `UV_OFFLINE=1`. No Java, database, device environment
or remote ontology lookup is required. Application behavior is independent
of the graph.

| Interface | Meaning of the result |
| --- | --- |
| `just ontology::check` | The local graph passes the documented validation rules. Invalid or unevaluated required checks return a nonzero status. |
| `just ontology::test` | Run [OWL DL checks on the working tree](#owl-dl-tests), [validator regressions](../tools/ontology/tests/test_validation.py), [saved competency cases](../ontology/tests/cases/), [evaluator tests](../tools/ontology/tests/test_cases.py) and [audit regressions](../tools/ontology/tests/test_audit.py). Supply one repository-relative Turtle case path to run that case alone. |
| `just ontology::audit` | [Compare structured claims](#review-across-sources) in the working tree. Discrepancies are advisory. Incomplete extraction or execution failure returns a nonzero status. |

The full suite uses four pytest workers. The OWL DL controls and the test
of the working-tree modules share one worker so the controls run only once.
Running a single Turtle case bypasses pytest.

### Required validation scope

The [module checker](../tools/ontology/vocabulary.py) parses each domain module
separately with RDFLib. It checks the five ontology IRIs, the local import
map, direct namespace ownership, references in the merged graph and a
single declaration kind per public IRI. Each preferred label and definition
must be nonempty, language-tagged and unique per language, including English.
Only fixed vocabulary individuals and their approved assertions are allowed.
Catalog and operational instances fail even when the RDF is syntactically valid.

The checker applies a bounded set of rules to **explicit assertions**.

| Form | Required check |
| --- | --- |
| Enumeration and identity | `redcon:Level` is equivalent to an `owl:oneOf` list containing exactly `redcon:REDCON-1` through `redcon:REDCON-4`. `txing:LinkRole` enumerates watch and action. Separate `owl:AllDifferent` lists cover the levels and all declared capability kinds. Check explicit `owl:differentFrom` pairs, including eligibility and verified execution. |
| Class relationships | Follow named `rdfs:subClassOf` links and reject classes or values classified under both sides of a disjoint pair. Preserve the declared role, type, state and readiness distinctions. Check each declared domain or range union against the roles permitted for that property. |
| Properties | Check explicit domain and range membership for vocabulary facts. Supported data ranges are integer, string and Boolean. Functional properties allow at most one asserted value per subject. Inverse-functional properties limit each town account and lifecycle projection to one asserted owner. Each REDCON IRI must carry its assigned integer code and matching English labels. |
| Cardinality | Require both minimum and maximum cardinality one on `capability:shadow` for `capability:Binding`. Actual shadow mappings belong to the catalog audit. |
| Other restrictions | Match the explicit `owl:hasValue` and `owl:someValuesFrom` restrictions for watch support, town account and readiness, installation infrastructure and AWS-hosted runtimes. Reject unrecognized forms. |

[pySHACL](https://github.com/RDFLib/pySHACL) runs Meta-SHACL on the
[shapes](../ontology/shapes/vocabulary.ttl) and SHACL Core on the merged
graph with inference disabled. Required targets and property paths are
checked independently. The shapes cover level metadata, message lifecycles
and availability, Office presentation and evidence requirements. Death
indicates unavailability. Agent execution needs distinct evidence of
eligibility and a verified run. Simulation needs a fresh session.

The [binding shape](../ontology/shapes/capability.ttl) targets instances
that stay outside the vocabulary. The check runs it separately against
temporary bindings with matching and case-mismatched names, a missing shadow
and two distinct shadows. The expected report checks both cardinality and
the local SPARQL name constraint.

The [SPARQL query](../tools/ontology/queries/readiness.rq) returns one row per
live report and target, with separate Booleans for target satisfaction and
strict readiness order. The [validator](../tools/ontology/validate.py) checks all
16 pairs, including the nine negative target cases. For REDCON-1 through
REDCON-3 the reported code must be at most the target code. Only REDCON-4
satisfies a REDCON-4 request.
Every pair is tested by reversing its assertion in an isolated graph.

Failures identify the source, rule, term IRI when available and reason.
Unsupported logical forms, missing targets or reports, external query
datasets, duplicate rows and incomplete results fail the check. A pass
establishes conformance within this scope. It leaves full OWL DL consistency,
possible unstated facts and agreement with runtime sources open.

### OWL DL tests

The full `just ontology::test` suite checks the five working-tree modules
together under [OWL 2 Direct Semantics](https://www.w3.org/TR/owl2-direct-semantics/#Inference_Problems).
[pyHermiT](https://pypi.org/project/pyHermiT/) and
[pyowl-core](https://pypi.org/project/pyowl-core/) are required test
dependencies. A missing package fails the suite. Bounded validation, audit
and single-case runs use the base dependencies and retain their own semantics.

The [tests](../tools/ontology/tests/test_reason.py) check five controls in
fresh processes. The [cardinality fixture](../ontology/tests/reason/cardinality.ttl)
requires two shadows on a subclass that inherits a maximum of one.
The [disjointness fixture](../ontology/tests/reason/disjoint.ttl) inherits
two incompatible types. In both cases the subclass must be empty, which
allows a consistent ontology until a witness asserts membership. A positive
control lowers the minimum to one and keeps the witness. The working-tree
test requires all five results to match their expected verdicts and class IRIs.

The suite fails if the modules are globally inconsistent or if any declared
named class is unsatisfiable. The worker checks global consistency first.
For a consistent ontology it queries each named class and reports the IRIs
of impossible classes. A failed control, unsupported input, incomplete mapping,
reasoner warning, unknown answer or 20-second per-process timeout fails the
suite without a reliable verdict.

The [worker](../tools/ontology/dl.py) uses the local loader to check and merge
imports. It removes ontology headers and known descriptive annotations,
then supplies the remaining RDF as a single offline Turtle document.
It checks complete triple consumption and compares pyowl-core's axiom set
with an independent translation of the RDFLib graph. The translation covers
the module forms above plus unqualified minimum and maximum object cardinality
and class assertions for the controls. Extending this fragment requires a
coverage test. pyowl-core 0.2.1 reports `OWL2DL_CLOSURE_VALIDATION_PENDING`
even for a single document. The worker includes this notice in the test output.
The local import map and supported datatypes are checked separately.
The tests do not certify general OWL 2 DL profile conformance.

[Issue #223](https://github.com/mparkachov/txing/issues/223) records the
evaluation and decision to include reasoning in the full suite. For example,
excluding a type shared by all members of an enumeration can make a subclass
impossible even when the bounded checker passes. To reproduce the suite on
the portable backend, set `PYHERMIT_BACKEND=python` before running it.

## Test-driven ontology development

Use test-driven development for changes to domain knowledge. Start with a
competency question and an expected result drawn from an agreed requirement.
Run the case against the current ontology. For new behavior, show that the
test fails for the intended semantic reason, make the smallest authorized
change, then rerun the case and the full suite. Keep passing cases that
capture existing decisions. Parser errors and unsupported tests cannot
establish the initial failure.

### Standards and test artifacts

Store reviewed cases with stable IRIs in Turtle under [ontology/tests/cases/](../ontology/tests/cases/).
Keep premises, synthetic examples and expected results separate from the
domain modules. Each case records the original wording, tested modules,
formal question, relevant assumptions, semantics and expected outcome.
Run cases locally with the locked Python tooling and isolate fixtures between
cases. Reuse the same evaluator for interactive checks and regression tests.

| Question | Formal test and evidence |
| --- | --- |
| What must follow, or what is possible? | Use the [W3C OWL 2 test vocabulary and case types](https://www.w3.org/TR/owl2-conformance/#Test_Cases) for entailment, non-entailment, consistency and inconsistency. Record the premises, conclusion or non-conclusion where applicable, and reasoning semantics. |
| What answers does this graph contain? | Use [SPARQL 1.1](https://www.w3.org/TR/sparql11-query/) over an explicitly asserted or inferred graph. Compare `ASK` or `SELECT` results against [SPARQL Results JSON](https://www.w3.org/TR/sparql11-results-json/). |
| Does the supplied graph meet a requirement? | Use [SHACL](https://www.w3.org/TR/shacl/) and check the validation report, including the expected focus node and constraint for violations. |

Prefer W3C terms and result formats. Use the [OWLUnit vocabulary](https://github.com/luigi-asprino/owl-unit#competency-question-verification)
only for competency-question metadata that connects prose to a query and its
expected result, such as `hasCompetencyQuestion`, `hasSPARQLUnitTest` and
`hasExpectedResult`. Document the supported subset. OWLUnit is a community
convention. Its Java runner is outside the PoC. Reusing the W3C conformance
suite's vocabulary for domain tests makes no claim of reasoner certification.

### Running a case

From the repository root, run one case or the complete suite.

```sh
just ontology::test ontology/tests/cases/managed.ttl
just ontology::test
```

The [runner](../tools/ontology/cases.py) starts a separate local process per case
with a 20-second limit. Both commands use the [same evaluator](../tools/ontology/competency.py).
An expectation mismatch returns nonzero and includes the actual result.
Errors and timeouts return nonzero without a verdict. Reproduction requires
only the locked project and the local source files.

Use the closest saved case as a template. Each file has one case IRI
`https://txing.dev/ontology/tests/<filename without .ttl>`. Put the original
question in `cq:hasCompetencyQuestion`, the interpretation and assumptions
in `rdfs:comment`, and `<https://txing.dev/ontology>` in `dct:source`. The loader
checks the complete graph from the same entry point as validation and audit.
The question and comment have no effect on entailment.

| Case type | Input, expectation and scope |
| --- | --- |
| [PositiveEntailmentTest](../ontology/tests/cases/managed.ttl) and [NegativeEntailmentTest](../ontology/tests/cases/sleep-open.ttl) | Use `t:premiseOntology` and one ground triple in `t:conclusionOntology` or `t:nonConclusionOntology`. The verdict distinguishes a derivation, a contradiction on adding that triple, and neither. A negative entailment test expects no derivation. |
| [ConsistencyTest](../ontology/tests/cases/without-aws.ttl) and [InconsistencyTest](../ontology/tests/cases/distinct-shadows.ttl) | Add `t:premiseOntology` as a proposed witness after checking the baseline and optional background separately. Expect no detected contradiction or a detected conflict respectively. The AWS cases test both [an explicit representation](../ontology/tests/cases/with-aws.ttl) and an explicit zero maximum. |
| [mf:QueryEvaluationTest](../ontology/tests/cases/agent-evidence.ttl) | Use `cq:hasSPARQLUnitTest` and `cq:hasExpectedResult` for local SELECT or [ASK](../ontology/tests/cases/sleep-ask.ttl). Compare Boolean answers or projected variables, IRI and literal bindings, and multiplicity. Row order matters with ORDER BY. Use `tc:Asserted` or `tc:RL`. Remote datasets and SERVICE are rejected. |
| [sht:Validate](../ontology/tests/cases/shadow-graph.ttl) | Use `tc:Asserted`, inline Turtle in `tc:shapes` and an expected `sh:ValidationReport` in `mf:result`. The [graph evaluator](../tools/ontology/graph_cases.py) checks conformance and the exact multiset of focus node, path and constraint component. Use active class or individual targets and direct property paths with count, class, datatype or required-value constraints. Empty targets fail. |

`t:` denotes the W3C test ontology, `cq:` the three OWLUnit metadata
predicates above, and `tc:` the local `https://txing.dev/ontology/test#`
extensions. `tc:regime` selects the graph. Optional `tc:given` contains
background facts that must be consistent before any test, even an expected
contradiction. The ontology fields and background use self-contained Turtle
strings. This local convention reuses the W3C case types and generic input
properties without claiming an OWL conformance-suite serialization.

OWL cases require `t:semantics t:RDF-BASED` and `tc:regime tc:RL`. The
evaluator uses [OWL RL/RDF rules](https://www.w3.org/TR/owl2-profiles/#Reasoning_in_OWL_2_RL_and_RDF_Graphs)
through `owlrl`. Allow declared classes and object properties, named values,
`urn:example:` individuals, equality and explicit inequality. A premise may
also assert membership in a zero-maximum restriction on an object property.
This keeps a proposed absence explicit under open-world semantics. The
evaluator rejects unsupported fixture axioms and semantics. A rule closure
can miss consequences outside this fragment. A consistency pass means the
rules found no contradiction. Related axioms in the output provide context
for review and do not constitute a complete proof trace.

### Test-driven example

The range of [txing:manages](../ontology/txing.ttl) independently specifies
that a managed subject is a txing. In a disposable copy of
[managed.ttl](../ontology/tests/cases/managed.ttl), use the reversed premise
`<urn:example:subject> txing:manages <urn:example:rig>`. The positive
entailment test fails with `REFUTED` because the subject is now the managing
rig. Change only that premise to
`<urn:example:rig> txing:manages <urn:example:subject>`. The same expectation
passes with `ENTAILED`. The suite exercises both directions and keeps the
corrected case. The domain ontology stays unchanged.

### Checking a statement in prose

Invoke the [shared skill](../.agents/skills/ontology/SKILL.md) explicitly
from the repository root or a subdirectory.

| Client | Example |
| --- | --- |
| Codex (Ontology check) | `$ontology Can a rig also be a txing?` |
| Claude Code | `/ontology Can a rig also be a txing?` |

[Codex](https://learn.chatgpt.com/docs/build-skills) reads the skill from
`.agents/skills/ontology/`. [Claude Code](https://code.claude.com/docs/en/skills)
loads the same directory through the `.claude/skills/ontology` symlink.
The coding agent translates the statement and explains the result.
The local evaluator determines the verdict.
When the developer asks an open question, treat the claim as a hypothesis.
Never derive a regression expectation from the observed result alone.

1. Identify the term IRIs, quantifiers, negation and context. Resolve material
   ambiguity with the developer, especially the difference between *can*,
   *must* and *is recorded*. Show the interpretation and formal test.
2. Check the baseline under the declared semantics. Use
   `just ontology::test ontology/tests/cases/rig-txing.ttl` for this example.
   The [case](../ontology/tests/cases/rig-txing.ttl) first establishes a rig
   and then proposes the additional type. Together they assert

   ```turtle
   @prefix txing: <https://txing.dev/ontology/> .
   <urn:example:subject> a txing:Rig, txing:Txing .
   ```

3. Give the answer in plain language with the actual result, relevant IRIs,
   supporting axioms or query bindings, source locations and a reproducible
   case. Explain any limits of the selected engine. In this example OWL RL
   detects a conflict only when both types are asserted together. The axiom
   `txing:Txing owl:disjointWith txing:Rig` rules out a single individual being both.
   The verdict is `INCONSISTENT`. The regression passes because it expected
   that conflict. The answer to the possibility question is no.

For a new interactive question use a temporary case under repository `tmp/`
and provide its complete Turtle with the reproduction command. Leave tracked
sources unchanged.
Save a regression case when requested or as part of an authorized ontology
change. A request to check a statement never authorizes changing the ontology
to make the statement true.

For a logical assertion, distinguish proof, refutation and an open question.
Non-entailment alone does not establish the opposite. An empty query result
only describes the queried graph. For example, the seven asserted REDCON
target pairs allow an [exact table check](../ontology/tests/cases/targets.ttl).
The absence of `redcon:REDCON-1 redcon:meetsTarget redcon:REDCON-4`
alone cannot prove an OWL prohibition. Likewise, a test of the shadow limit
must establish that the two proposed shadows are distinct. With two IRIs
alone, [the maximum can force equality](../ontology/tests/cases/shadow-aliases.ttl).

Report inconsistent premises, unsupported constructs, timeouts and incomplete
reasoning separately from a logically undecided claim. A required test with
no reliable verdict cannot pass. Keep the claim's truth separate from the
test outcome. A regression test expecting inconsistency passes when the
specified contradiction is detected.

## Review across sources

Run `just ontology::audit` to compare the working tree, including uncommitted
edits. The [audit](../tools/ontology/audit.py) reads local files into memory.
It leaves the sources unchanged and writes no instance catalog. Run
`just ontology::check` separately for the full vocabulary checks.

| Source | Comparison |
| --- | --- |
| Device manifests | Known capabilities, valid level codes, declared prerequisites and same-named shadow contracts. Check command targets and report rules independently. |
| [Office descriptors](../office/src/sparkplug-model.ts) | Level codes, public names and colors. |
| [Root README](../README.md#operating-posture) | Technical calls, postures, public names and colors, accounting for declared aliases such as amber. |
| [Docs index](README.md#current-named-shadow-capabilities) and [development guide](development.md#current-named-shadows) | Missing, unexpected or divergent device capability inventories against manifests. Keep town and rig entries outside the device comparison. |

The report lists coverage followed by findings. For example,
`inventory.missing.index.virtual-quad` means the docs index omits a device
with a manifest. Each ID uses the comparison and its subject, so line moves
leave the ID intact. Each finding gives the term IRI, both claims and their
locations. Markdown and TypeScript use line numbers. A suffix such as
`manifest.toml#redcon_rules.2` selects a TOML key. A missing row points to
the section heading or table header.

| Result | Exit | Interpretation |
| --- | --- | --- |
| `CLEAN` | 0 | All covered comparisons agree. |
| `ADVISORY` | 0 | Extraction succeeded. Review the differences and decide which source, if any, to change. |
| `INCOMPLETE` | 2 | A required source or field could not be evaluated. Review the diagnostics and rerun after restoring coverage. Independent findings may still be available. |

The [source readers](../tools/ontology/audit_sources.py) support the current
`devices/*/manifest.toml` layout with explicit command levels and report
rules. Capability prerequisites must occur in that device's declarations.
Optional metric rules use REDCON codes and opaque metric names. The audit
checks shadow names and the existence of schema and default files within the
repository. JSON contents and runtime behavior are outside its scope.

Office's literal `redconDescriptors` record uses `postureName` for the
English public name (`skos:altLabel`). The README table separately names
the technical call (`skos:prefLabel`) and posture (`redcon:postureName`).
Each color shown must match `redcon:color` or a declared `redcon:colorAlias`.
The guides use one bullet list per linked section. Capability order is
immaterial. The comparison excludes `town` and the [rig types](../shared/aws/python/src/aws/type_catalog.py)
`raspi`, `cloud` and `local`. Update the readers and their regression cases
when these formats or the rig inventory change.

### Agent guidance and semantic review

[Root agent guidance](../AGENTS.md) routes ordinary work anywhere in the
repository to the relevant modules. It links both Turtle and tooling edits
to the same [authoring instructions](../tools/ontology/AGENTS.md), preserving
the Turtle and Justfile layout. Existing contracts govern behavior.

Explicitly invoke [Ontology audit](agent-guidance/ontology-audit/SKILL.md)
for a read-only semantic review. Use the [ontology check](#checking-a-statement-in-prose)
for a formal test of a single claim.

| Client | Example |
| --- | --- |
| Codex | `$ontology-audit Compare TBot recovery prerequisites and the evidence Office uses to show a running agent.` |
| Claude Code | `/ontology-audit Compare TBot recovery prerequisites and the evidence Office uses to show a running agent.` |

The [Codex](https://learn.chatgpt.com/docs/build-skills) registration at
`.agents/skills/ontology-audit` and the [Claude Code](https://code.claude.com/docs/en/skills)
registration at `.claude/skills/ontology-audit` both link to
`docs/agent-guidance/ontology-audit/`. Maintain the workflow there.
Keep `allow_implicit_invocation: false` in the Codex metadata and
`disable-model-invocation: true` in the skill frontmatter for Claude Code.

The review runs both local checks and traces claims through current
implementation, tests, manifests, contracts and guides. It reports structured
findings alongside semantic discrepancies, agreements and coverage gaps in
chat. For example, compare the [rig guide](components/rig.md) with
[TBot prerequisites](../devices/tbot/manifest.toml) and the
[MAVLink contract](contracts/board-mavlink.md). Trace the
[agent evidence](contracts/agent-shadow.md#device-and-office-boundaries)
from the eligibility report through the Office badge. The developer decides
whether any source should change. The review leaves files and trackers alone.

## Adoption

Evaluate the initial report on a recorded repository revision, including
any working-tree differences. Preserve unresolved findings, coverage limits,
reasoner evidence and a recommendation on terminology authority in the
assessment Issue. Developers decide corrections separately. The README
records the agreed REDCON terminology. Replacing duplicate definitions
in domain guides with ontology references remains a follow-up after
vocabulary review. The advisory vocabulary leaves runtime behavior
unchanged and requires no deployment.

## Ontology visualization

[Decision #226](https://github.com/mparkachov/txing/issues/226) gives each
[homepage concept](../www/index.html) a focused graph. Choosing a starting
term keeps the subject visible even when other classes have more neighbors.
For example, the Concept graph starts at `txing:Txing`, and the readiness
graph starts at the class that enumerates the four REDCON levels. These
graphs replace the proposed ranked overview, custom browser and
`ontology/views/` annotations.

### Decision on graph depth

The [developer review in #235](https://github.com/mparkachov/txing/issues/235)
established **two hops for all six chapter graphs**. Follow visible
relationships in either direction from each starting term. The second hop
shows how a direct neighbor connects to the rest of the model. For example,
starting at `txing:Capability` reaches `capability:agent` in one hop and
its evidence requirements in two. Type links also retain the classes of
visible neighbors.

The additional links make some views denser. Keep the same depth across
chapters so readers can explore each topic with the same amount of context.
The full ontology graph has no focus filter or hop limit. These choices
affect visualization only.

### Generate and check the graphs

Run either command at the repository root with Just and uv. The second
also generates the graphs before testing them.

```sh
just www::maps
just www::test-maps
```

Open any HTML file in `tmp/www/maps/` directly in a browser. Each file
includes the viewer and its data, so it works offline. Local recipes use
uv to select Python 3.13. [Cloudflare Pages](components/www.md#dashboard-settings)
uses its preinstalled Python. Both run the same script to install the
[pinned publishing dependencies](../tools/www/requirements.txt) with pip
in `tmp/www/venv/`. This environment is separate from the
Python 3.15+ ontology tools. Generated files are disposable.

| View | File | Starting terms |
| --- | --- | --- |
| Full ontology | `full.html` | All five modules, no focus filter |
| Concept | `txing.html` | `txing:Txing` |
| Industry standards | `lifecycle.html` | `txing:MessageType`, `txing:Availability`, `txing:Lifecycle` |
| Military readiness | `readiness.html` | `redcon:Level` |
| Software stack | `capabilities.html` | `txing:Capability` |
| Distributed AI | `agent.html` | `capability:agent`, `capability:executionEligibility`, `capability:verifiedExecution` |
| Full-stack coverage | `office.html` | `txing:Office`, `txing:Witness` |

### What the graphs show

The [build script](../tools/www/pages.py) selects titles, starting
terms and display options. It stages the five top-level Turtle modules with
each document's public URL as its Turtle `@base` so relative references
such as the capability shape resolve to public URLs. Published Turtle
files retain their original bytes. The [ttl3d CLI](https://pypi.org/project/ttl3d/)
derives the nodes, labels, definitions, links and layout.

The [Ontology page](../www/guide/ontology/index.md) links to the full graph
and six chapter graphs. All seven start in 3D with node and edge relation
labels visible.

The full graph and Concept draw schema relationships to show how a txing
relates to other terms. The other five graphs show `rdfs:domain`, `rdfs:range`,
`rdfs:subClassOf` and `owl:disjointWith` in the node details to reduce
clutter. A schema link makes no claim about a particular device.
The agent graph lets readers follow the two evidence requirements from
`capability:agent`. Eligibility comes from the Sparkplug projection.
Verified execution needs evidence from the agent shadow.

After a vocabulary change, regenerate the maps. The [graph tests](../tools/www/test_maps.py)
compare visible txing labels and definitions with the source Turtle, check
the chapter selections and verify that the full graph includes every named
domain term. Even the full graph omits some OWL axioms. Use the
[ontology tools](#validation-and-reasoning) for formal
answers. Validation, competency tests, reasoning and audit never load the
graphs or depend on the publishing environment.
