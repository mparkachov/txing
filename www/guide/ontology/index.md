# Ontology

The txing ontology gives developers and coding agents a shared vocabulary for the architecture. It connects a term to its definition, the rules that apply to it and the other terms it depends on.

[Explore the full ontology](full.md){ .md-button .md-button--primary }

The full graph shows how all five modules connect. All graphs start in 3D with **node labels** and **edge relation labels** visible.

## Navigate a graph

- **Switch graphs** using the Ontology menu. Choose **Overview** to return here or **Open full screen** to view the current graph in a new tab.
- **Click a node** to open its full details, including its definition, properties and relationships. Click a relationship to jump to the connected node.
- **Switch between 3D and 2D** using the view controls. Drag the background to rotate in 3D or pan in 2D. Scroll to zoom in either view.
- **Search by label** and press **Enter** to open the closest match. Press **Esc** to close the details.

## Focus on one question

For example, a live report of **REDCON-2** satisfies a request for **REDCON-3**. To see why, open the [REDCON graph](readiness.md), click `REDCON-2` and follow its `meetsTarget` links.

| Graph | Question |
|---|---|
| [Txing](txing.md) | How does a rig manage a txing? |
| [Lifecycle](lifecycle.md) | Which Sparkplug messages report availability? |
| [REDCON](readiness.md) | Which reported levels satisfy a readiness request? |
| [Capabilities](capabilities.md) | What can a txing or rig support? |
| [Agent](agent.md) | What distinguishes eligibility from verified execution? |
| [Office and Witness](office.md) | Who projects state and who displays it? |

## Find a definition

The prefix tells you which Turtle file owns a term. For example, `txing:Capability` names the shared concept and `capability:agent` names one specific kind.

| Prefix | Turtle file | Example terms |
|---|---|---|
| `txing:` | [txing.ttl](/ontology/txing.ttl) | `Txing`, `Rig`, `Capability`, `REDCON` |
| `aws:` | [aws.ttl](/ontology/aws.ttl) | `IoTThing`, `NamedShadow` |
| `capability:` | [capability.ttl](/ontology/capability.ttl) | `Binding`, `agent`, `verifiedExecution` |
| `lifecycle:` | [lifecycle.ttl](/ontology/lifecycle.ttl) | `DBIRTH`, `NDEATH` |
| `redcon:` | [redcon.ttl](/ontology/redcon.ttl) | `Level`, `REDCON-2`, `meetsTarget` |

## Load the vocabulary

Start with [txing.ttl](/ontology/txing.ttl) and follow its four relative `owl:imports`.

To validate capability bindings, load the [SHACL file](/ontology/shapes/capability.ttl) separately. The shape IRI `https://txing.dev/ontology/shapes/CapabilityBinding` redirects to that file.

Use the full, case-sensitive IRI in RDF. For example, `capability:agent` expands to `https://txing.dev/ontology/capability/agent`. A request for this IRI redirects to the Turtle file that defines it.

The vocabulary is **advisory**. The [implementation contracts](https://github.com/mparkachov/txing/tree/main/docs/contracts) govern current behavior. See the [ontology architecture](https://github.com/mparkachov/txing/blob/main/docs/ontology-architecture.md) for validation and reasoning.
