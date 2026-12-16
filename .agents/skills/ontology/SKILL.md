---
name: ontology
description: Check a prose claim about txing with a local OWL, SPARQL or SHACL competency case. Use only when explicitly invoked.
disable-model-invocation: true
---

# Ontology check

Treat the ontology as advisory. A question authorizes a temporary test only.
Leave the ontology, saved cases, code, documentation and Git index untouched.
Save a regression case only when explicitly requested or during an authorized
ontology change. Never change the domain to make a question pass.

## Interpret the request

Read the testing section of [the architecture](../../../docs/ontology-architecture.md#test-driven-ontology-development)
and the relevant local modules under `ontology/`. Resolve every term to an
IRI. Use labels and notes for disambiguation only. Check formal axioms and
the import direction. State the interpretation, quantifiers, negation,
identity assumptions, scope and whether the graph is asserted or inferred.
If *can*, *must*, *is recorded*, *may be missing* or *is forbidden* could
materially change the answer, ask for clarification before choosing a test.

- For necessity, test a ground conclusion about a fresh representative with
  only the stated premises. Explain the scope of any generalization.
- For possibility, try a concrete witness. Put consistent background facts in
  `tc:given` and the proposed combination in `t:premiseOntology`. Explicitly
  distinguish different individuals with `owl:differentFrom`. Use a zero
  maximum to model absence where supported.
- For recorded facts use SELECT or ASK over the named graph regime. For
  conformance compare a SHACL report, including each focus, path and component.
  Keep a missing fact separate from a logical prohibition.

## Run the case

1. Reuse an exact [saved case](../../../ontology/tests/cases/) or adapt the closest
   one in a fresh directory under repository `tmp/`. Check the source module
   and local terms. Keep synthetic facts in the case. Show the formal question
   and expectation. For an open question label the expectation as a hypothesis.
   Never derive it from the observed output.
2. Run `just ontology::test <repository-relative-path.ttl>` from the repository
   root as a standalone command. Use the same evaluator for temporary and
   saved cases. Do not substitute a reading of prose or the general validator.
3. For an authorized domain edit, demonstrate an initial failure for the
   intended semantic reason. Preserve the agreed expectation, make only the
   authorized correction and rerun the case, `just ontology::check` and
   `just ontology::test`. Keep tests of existing decisions green.

## Explain the evidence

Give the plain-language answer first. Include the interpretation, actual
verdict and expected test outcome separately, applicable semantics, and the
command with a link to the saved case or complete temporary Turtle so it can
be recreated. Cite the case and relevant source files with current line
numbers. Trace the concrete axioms behind the inference or conflict, show
query bindings or describe the SHACL violations. State any unresolved limits.

An expected contradiction can pass while refuting the proposed combination.
No rule conflict establishes only a bounded result. Non-entailment alone
leaves the opposite open. A false ASK or empty SELECT concerns that graph.
On unsupported input, inconsistent background, timeout or incomplete
execution report the diagnostic and withhold the verdict. Never silently
weaken a claim to fit the evaluator.
