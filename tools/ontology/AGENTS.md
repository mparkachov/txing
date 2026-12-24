# Ontology authoring

Apply this guide to [the Turtle sources](../../ontology/) and their local
tools. Start with the [knowledge boundary](../../docs/ontology-architecture.md#knowledge-boundary)
for module ownership, imports and file placement.

## Preserve meaning and identity

- Search the [five modules](../../ontology/AGENTS.md#find-a-definition) for existing IRIs, labels, aliases and nearby
  relationships before adding a term. Reuse an existing IRI for the same
  meaning. Give a genuinely different concept its own IRI and definition.
- Keep each public IRI in its owning namespace. A wording change preserves
  the identifier. Never recycle an IRI. For an incompatible change, surface
  affected imports, queries, shapes, cases and external references and agree
  on migration with the developer before changing identity.
- Supply English `skos:prefLabel` and `skos:definition`. Use `skos:altLabel`
  for synonyms and `skos:scopeNote` for context. Cite the applicable contract
  or evidence with `dcterms:source`. In future guides, link the owning Turtle
  file and quote the full IRI, for example [agent](../../ontology/capability.ttl)
  (`https://txing.dev/ontology/capability/agent`). Avoid line-based term links.
- Check scope against current contracts, implementations, tests and manifests.
  Keep shared rules and fixed vocabulary values in the domain. Leave concrete
  types, assignments, per-type rules, deployment settings and observations
  with their owners. Qualify implementation conventions explicitly. Keep
  synthetic individuals in cases. Keep chapter focus and layout options
  in the [publishing recipe](../just/www.just).
- Existing contracts govern behavior. If sources disagree, report the IRI,
  competing claims, locations and decision needed. Preserve unresolved
  differences until the developer chooses a correction.

## Test changed knowledge

Follow [test-driven ontology development](../../docs/ontology-architecture.md#test-driven-ontology-development).
For a new constraint, first add a regression case under
[`ontology/tests/cases/`](../../ontology/tests/cases/) with a developer-agreed
expectation. Pick OWL for logical consequences, SPARQL for graph answers
or SHACL for conformance. Exercise the boundary with a counterexample and
a valid control. Add a regression under [tests/](tests/) for new checks
implemented in tooling.

From the repository root run `just ontology::test <repository-relative-case.ttl>`.
Confirm a failure for the intended semantic reason, make the authorized
change and rerun the case. Run `just ontology::check`, `just ontology::test`
and `just ontology::audit` separately. Report unresolved findings and gaps in
coverage. Keep the agreed expectation independent of the current output.
