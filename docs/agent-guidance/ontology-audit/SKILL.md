---
name: ontology-audit
description: Review txing ontology, implementation, tests, manifests and active guides for semantic discrepancies. Use only when explicitly invoked.
disable-model-invocation: true
---

# Ontology audit

Return a read-only review in chat. Leave sources, the Git index and trackers
untouched. Do not write reports, save cases, file tickets, query live systems
or choose a correction. Existing contracts govern behavior. The vocabulary
is advisory and a developer decides which source, if any, to change.

## Establish coverage

1. From the repository root, record `git rev-parse --short HEAD` and
   `git status --short`. Use the current working tree, including local edits.
   State the requested scope. For a general review, cover each domain module
   and describe how you sampled its consumers.
2. Run `just ontology::check` and `just ontology::audit` as separate commands.
   Record both outcomes. Keep advisory findings even on exit 0. Carry forward
   each structured ID, term and both claims with locations. Group repeated
   findings only if the evidence for each remains clear.
3. If validation fails, qualify any conclusions that depend on the vocabulary.
   Report missing inputs, failed commands and incomplete extraction explicitly.
   Continue independent comparisons where possible. A clean structured audit
   leaves semantic questions open.

## Trace each claim

Use the [module map](../../../docs/ontology-architecture.md#knowledge-boundary)
and [review scope](../../../docs/ontology-architecture.md#review-across-sources).
Resolve labels to full IRIs. Compare the owning definition, annotations and
formal constraints with the applicable manifest, active contract and guide.
Follow the implementation from producer to consumer and inspect the tests
that exercise the same conditions. Distinguish tests read from tests run.
Look beyond the deterministic findings even when there are none.

Compare the same device type, lifecycle, time and observation point. Check
whether a statement concerns permission, a prerequisite, a report or a verified
outcome. Test apparent conflicts against counterexamples and narrower scopes.
Treat missing assertions as gaps in evidence. A rule for one device may belong
only in its manifest. Keep prose interpretation distinct from formal entailment.

## Report

Lead with findings. For each, include a stable ID, category, affected or nearest
term IRI, scope, both claims or the specific gap, file and line references,
why the distinction matters and the open decision for the developer.
For missing evidence, identify where you looked. Choose the category that
best explains the evidence.

- **Contradiction** — incompatible definitions or behavior under the same conditions.
- **Undocumented knowledge** — a rule supported by implementation or tests with no corresponding guidance found.
- **Missing concept or relationship** — a distinction the current vocabulary cannot express.
- **Ambiguous terminology** — multiple plausible readings of a term or claim.
- **Contextual exception** — a narrower rule whose applicability needs clarification.

Separate confirmed agreements from findings. End with revision, commands,
coverage by source, exclusions, uncertainties and unreviewed areas. Report
no discrepancies only for the comparisons actually completed.
