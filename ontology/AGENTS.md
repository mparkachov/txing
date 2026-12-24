# Ontology naming and discovery

The [slash IRI and file ownership decision](../docs/ontology-architecture.md#slash-iris-and-file-ownership)
applies to the top-level Turtle modules. The vocabulary remains advisory. Follow the
[authoring guide](../tools/ontology/AGENTS.md) and
[architecture](../docs/ontology-architecture.md) for term identity, scope
and testing.

## Find a definition

Coding agents should be able to find a term in one local search. The prefix
before `:` is the filename stem. For example, from the repository root,
`rg -n -A 6 '^capability:agent a ' ontology/capability.ttl` finds the capability
reported by the `capability.agent` metric. Follow its evidence links to distinguish
execution eligibility from a verified run.

| Prefix | Owning file | Ontology IRI | Examples |
| --- | --- | --- | --- |
| `txing:` | [txing.ttl](txing.ttl) | `https://txing.dev/ontology` | `txing:Txing`, `txing:Capability`, `txing:REDCON` |
| `aws:` | [aws.ttl](aws.ttl) | `https://txing.dev/ontology/aws` | `aws:IoTThing`, `aws:NamedShadow`, `aws:shadowOf` |
| `capability:` | [capability.ttl](capability.ttl) | `https://txing.dev/ontology/capability` | `capability:agent`, `capability:Binding` |
| `lifecycle:` | [lifecycle.ttl](lifecycle.ttl) | `https://txing.dev/ontology/lifecycle` | `lifecycle:NDEATH`, `lifecycle:indicates` |
| `redcon:` | [redcon.ttl](redcon.ttl) | `https://txing.dev/ontology/redcon` | `redcon:Level`, `redcon:REDCON-2`, `redcon:ruleLevel` |

## Choose a namespace

Choose by meaning. A term's importance, OWL type or use in several files
does not determine its namespace.

- Use `txing:` for top-level concepts that name a domain, such as
  `txing:Capability`, `txing:Lifecycle` and `txing:REDCON`, and for concepts
  and relationships shared across domains, such as `txing:ReportedState`
  and `txing:manages`.
- Use the domain prefix when a term needs that domain's context to make
  sense. For example, `redcon:Level` describes a readiness level and
  `capability:Binding` binds a capability to its owner. Keep
  these terms in their domain even when other modules reference them.

For REDCON, `txing:REDCON` names the readiness state. `redcon:Level` is the
class of its four possible values. Use `redcon:ruleLevel` to link a
`redcon:LevelRule` to a named value such as `redcon:REDCON-1`. Use
`redcon:code` to link that value to its integer encoding (`1`).

## Name and place terms

- Use the full, singular, lowercase domain prefix consistently in declarations
  and references. Avoid default prefixes and aliases such as `cap:` or `red:`.
  Keep established external prefixes such as `owl:`, `skos:` and `saref:`.
- Read the prefix and local name together. Omit the domain name from the
  local name when the prefix supplies enough context, as in `capability:Binding`
  and `redcon:Level`. Keep `skos:prefLabel` meaningful on its own, such as
  `"Capability binding"@en`.
- Keep words that distinguish concepts or complete a relationship.
  For example, `txing:TxingType` distinguishes a txing type from
  `txing:RigType`, and `lifecycle:usesLifecycle` names what a type uses.
  Preserve established identifiers such as `redcon:REDCON-1`.
- Append `/` to the ontology IRI to form its namespace, then append the
  case-sensitive local name. For example, `txing:Capability` expands to
  `https://txing.dev/ontology/Capability` and `capability:agent` expands to
  `https://txing.dev/ontology/capability/agent`. Keep `#` and `.ttl` out of
  txing domain term IRIs.
- Declare each domain term exactly once in its owning file. Start the
  declaration on its own line with `prefix:LocalName a`. Other files may
  reference it using the same prefix and local name. Moving a declaration
  to another module changes its namespace and IRI. Agree on the migration
  with the developer first.

Choose the local name of each txing term by its declared OWL type.

| OWL type | Naming convention | Examples |
| --- | --- | --- |
| `owl:Class` | PascalCase, preserving established capitalization such as `IoT` | `aws:IoTThing`, `aws:NamedShadow`, `redcon:LevelRule` |
| `owl:ObjectProperty` | camelCase | `aws:shadowOf`, `txing:hostedOn` |
| `owl:DatatypeProperty` | camelCase | `aws:shadowName`, `redcon:code` |
| `owl:NamedIndividual` | Preserve domain spelling, including case, hyphens and dots in catalog keys and protocol names | `capability:mavlink`, `lifecycle:DBIRTH`, `redcon:REDCON-1`, `redcon:DCMD.redcon` |

Express types and relationships explicitly in RDF. Capitalization helps
readers find terms but cannot establish their type. Changing the case of
a local name changes its IRI. Update all references, including SHACL shapes,
when a rename is approved.

## Load the complete vocabulary

Start at `txing.ttl`. Only this file declares `owl:imports`, using relative
Turtle filenames for every domain module. Keep imports one-way. The other
files provide partial definitions and may refer to terms declared elsewhere.
Keep shapes and test cases outside the import graph. Configure the
[chapter graphs](../docs/ontology-architecture.md#ontology-visualization)
in the publishing recipe.

Use `<https://txing.dev/ontology>` as the `dct:source` of saved competency
cases. Validation, audit and reasoning share the same local import map in
[vocabulary.py](../tools/ontology/vocabulary.py). For naming-only edits,
check declaration ownership and compare the merged graph before and after
the edit, accounting for any explicitly approved IRI changes.
