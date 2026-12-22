"""Local module boundaries and the small OWL fragment used by txing."""

from pathlib import Path

from rdflib import BNode, Graph, Literal, Namespace, URIRef
from rdflib.namespace import DCTERMS, OWL, RDF, RDFS, SKOS, XSD

BASE = "https://txing.dev/ontology/"
TXING = Namespace(BASE)
AWS = Namespace(BASE + "aws/")
CAP = Namespace(BASE + "capability/")
LIFECYCLE = Namespace(BASE + "lifecycle/")
RED = Namespace(BASE + "redcon/")
SAREF = Namespace("https://saref.etsi.org/core/")
ENTRY = "txing"
MODULES = {
    ENTRY: TXING,
    "aws": AWS,
    "capability": CAP,
    "lifecycle": LIFECYCLE,
    "redcon": RED,
}
MODULE_IRIS = {name: URIRef(ns.rstrip("/")) for name, ns in MODULES.items()}
LEVELS = {RED[f"REDCON-{i}"]: i for i in range(1, 5)}
PROPERTIES = {OWL.ObjectProperty, OWL.DatatypeProperty}
KINDS = PROPERTIES | {OWL.Ontology, OWL.Class, OWL.NamedIndividual}
NOTES = {SKOS.prefLabel, SKOS.altLabel, SKOS.scopeNote, SKOS.definition, DCTERMS.source}
AXIOMS = {
    OWL.Class: {RDFS.subClassOf, OWL.equivalentClass, OWL.disjointWith},
    OWL.NamedIndividual: {OWL.differentFrom},
    OWL.ObjectProperty: {RDFS.domain, RDFS.range},
    OWL.DatatypeProperty: {RDFS.domain, RDFS.range},
}
UNIONS = {
    (TXING.representedBy, RDFS.domain): {TXING.Town, TXING.Rig, TXING.Txing},
    (TXING.hasRuntime, RDFS.domain): {TXING.Txing, TXING.Rig},
    (TXING.subject, RDFS.range): {TXING.Txing, TXING.Rig},
    (CAP.boundTo, RDFS.range): {TXING.Txing, TXING.Rig},
    **{(prop, RDFS.domain): {TXING.TxingType, TXING.RigType}
       for prop in (LIFECYCLE.usesLifecycle, CAP.declares, RED.commandableLevel, RED.rule, RED.transition)},
}
EXTERNAL = {
    **dict.fromkeys(NOTES, OWL.AnnotationProperty),
    **dict.fromkeys((SAREF.State, SAREF.StateValue, SAREF.Command), OWL.Class),
    **dict.fromkeys((SAREF.isValueOfState, SAREF.targets), OWL.ObjectProperty),
}
# Only controlled values belong in the domain graph. Operational individuals
# and assertions belong in manifests, runtime reports or isolated test data.
VALUE_CLASSES = {
    TXING.Lifecycle, TXING.Availability, TXING.MessageType, TXING.Capability, TXING.LinkRole, TXING.SystemComponent,
    CAP.OfficePresentation, CAP.EvidenceKind, RED.Level, SAREF.Command, SAREF.State,
}
VALUE_PROPERTIES = {
    LIFECYCLE.projects, LIFECYCLE.readsProjection, LIFECYCLE.projectionCapability,
    CAP.usesPresentation, CAP.providesLinkRole, RED.requiresTxingLink, RED.publishesCommand,
    LIFECYCLE.inLifecycle, LIFECYCLE.indicates, CAP.presentedAs, CAP.requiresEvidence,
    CAP.evidenceFrom, RED.code, RED.postureName, RED.color, RED.colorAlias, RED.meetsTarget,
    RED.moreReadyThan, RED.commandFor, SAREF.isValueOfState, SAREF.targets,
}
INVERSE_FUNCTIONAL = {AWS.townAccount, LIFECYCLE.projects}
ENUMERATIONS = {RED.Level: set(LEVELS), TXING.LinkRole: {TXING.watchLink, TXING.actionLink}}
ONE = Literal(1, datatype=XSD.nonNegativeInteger)
# Closed list of supported anonymous restrictions. Both the class relationship
# and the restriction must match, so an unsupported axiom cannot be skipped.
RESTRICTIONS = {
    (CAP.Binding, RDFS.subClassOf, CAP.shadow, OWL.minCardinality): ONE,
    (CAP.Binding, RDFS.subClassOf, CAP.shadow, OWL.maxCardinality): ONE,
    (TXING.Txing, RDFS.subClassOf, TXING.supportsLinkRole, OWL.hasValue): TXING.watchLink,
    (TXING.Town, RDFS.subClassOf, AWS.townAccount, OWL.someValuesFrom): AWS.Account,
    (TXING.Town, RDFS.subClassOf, RED.fixedLevel, OWL.hasValue): RED["REDCON-1"],
    (TXING.Installation, RDFS.subClassOf, TXING.requiresInfrastructure, OWL.someValuesFrom): AWS.PlatformInfrastructure,
    (AWS.HostedRuntime, OWL.equivalentClass, TXING.hostedOn, OWL.someValuesFrom): AWS.HostingEnvironment,
}
FACETS = {key[3] for key in RESTRICTIONS}


class Invalid(ValueError):
    """A failed requirement with its source and rule."""


def fail(source, rule, term, message):
    focus = term if isinstance(term, URIRef) else "graph"
    raise Invalid(f"{source} [{rule}] {focus}: {message}")


class Module(Graph):
    # RDF graphs collapse repeated triples. Catch repeated public declarations
    # while the Turtle parser still sees both of them.
    def add(self, triple):
        subject, predicate, obj = triple
        if predicate == RDF.type and obj in KINDS and triple in self:
            raise Invalid(f"[identity] {subject}: repeated declaration as {obj}")
        return super().add(triple)


def parse(path: Path, source: str) -> Graph:
    if not path.is_file():
        fail(source, "module", None, "missing required file")
    graph = Module()
    try:
        graph.parse(data=path.read_bytes(), format="turtle", publicID=path.as_uri())
    except Invalid as error:
        raise Invalid(f"{source} {error}") from error
    except Exception as error:
        fail(source, "parse", None, f"invalid Turtle: {error}")
    return graph


def load(root: Path):
    graph = Graph()
    owners = {}
    for path in sorted(root.glob("*.ttl")):
        if path.stem not in MODULES:
            fail(path.name, "module", None, "unexpected module outside the local import map")
    for name, namespace in MODULES.items():
        file = f"{name}.ttl"
        module = parse(root / file, file)
        iri = MODULE_IRIS[name]
        imports = [dep for dep in MODULES if dep != ENTRY] if name == ENTRY else []
        expected = {(iri, URIRef((root / f"{dep}.ttl").as_uri())) for dep in imports}
        if set(module.subjects(RDF.type, OWL.Ontology)) != {iri}:
            fail(file, "module", iri, "expected exactly this ontology declaration")
        if set(module.subject_objects(OWL.imports)) != expected:
            names = ", ".join(f"{dep}.ttl" for dep in imports) or "none"
            fail(file, "imports", iri, f"expected local imports: {names}")

        for s in set(module.subjects()):
            if isinstance(s, URIRef) and s != iri and not (name == ENTRY and s in EXTERNAL):
                # The root namespace is also the prefix of every domain IRI.
                local = s.removeprefix(namespace)
                if (not s.startswith(namespace) or not local or any(c in local for c in "/#?")
                        or s in MODULE_IRIS.values()):
                    fail(file, "ownership", s, f"declare terms directly under {namespace}")
            if s in owners:
                fail(file, "ownership", s, f"already defined in {owners[s]}")
            owners[s] = file
        graph += module

    for term, kind in EXTERNAL.items():
        if set(graph.predicate_objects(term)) != {(RDF.type, kind)}:
            fail("txing.ttl", "reference", term, f"expected external declaration as {kind}")

    # All four imports contribute to one vocabulary. A leaf may refer to a
    # sibling or the root without importing it back.
    for s, p, o in graph:
        for ref in (p, o):
            if not isinstance(ref, URIRef) or not ref.startswith(BASE):
                continue
            if ref not in owners:
                fail(owners[s], "reference", s, f"undefined term {ref}")
    return graph, owners


class Profile:
    """Check explicit declarations and assertions before running SHACL."""

    def __init__(self, graph, owners):
        self.g = graph
        self.owners = owners
        self.kinds = dict(EXTERNAL)
        self.structures = set()

    def error(self, term, rule, message):
        fail(self.owners.get(term, "ontology"), rule, term, message)

    def check(self):
        self.declarations()
        self.statements()
        self.enumerations()
        self.classes()
        self.properties()
        for node in self.owners:
            if isinstance(node, BNode) and node not in self.structures:
                self.error(node, "unsupported", "orphan or unsupported anonymous expression")

    def declarations(self):
        for s in sorted(self.owners, key=str):
            if s in EXTERNAL:
                continue
            types = set(self.g.objects(s, RDF.type))
            for t in types:
                if t not in KINDS | VALUE_CLASSES | {OWL.Restriction, OWL.AllDifferent,
                                                     OWL.FunctionalProperty, OWL.InverseFunctionalProperty}:
                    rule = "catalog" if t in self.owners else "unsupported"
                    self.error(s, rule, f"unexpected type {t}")
            if isinstance(s, BNode):
                continue
            kinds = types & KINDS
            if len(kinds) != 1:
                self.error(s, "identity", "expected exactly one declaration kind")
            kind = self.kinds[s] = kinds.pop()
            if kind == OWL.NamedIndividual:
                if not types & VALUE_CLASSES or types - VALUE_CLASSES - {kind}:
                    self.error(s, "catalog", "expected a controlled vocabulary value")
                if TXING.Capability in types and not s.startswith(CAP):
                    self.error(s, "ownership", f"declare capability keys under {CAP}")
            else:
                allowed = {kind}
                if kind in PROPERTIES:
                    allowed.add(OWL.FunctionalProperty)
                if kind == OWL.ObjectProperty:
                    allowed.add(OWL.InverseFunctionalProperty)
                if types - allowed:
                    self.error(s, "identity", "incompatible declaration types")
            for prop in (SKOS.prefLabel, SKOS.definition):
                labels = list(self.g.objects(s, prop))
                langs = {v.language.lower() for v in labels if isinstance(v, Literal) and v.language and v.strip()}
                if "en" not in langs or len(langs) != len(labels):
                    self.error(s, "annotation", f"require nonempty {prop} once per language including en")

    def statements(self):
        for s, p, o in self.g:
            if isinstance(s, BNode):
                if p not in FACETS | {RDF.type, RDF.first, RDF.rest, OWL.oneOf, OWL.unionOf,
                                      OWL.distinctMembers, OWL.onProperty}:
                    rule = "catalog" if p in self.owners else "unsupported"
                    self.error(s, rule, f"unexpected anonymous assertion {p}")
                continue
            if p in NOTES | {RDF.type, RDFS.label, RDFS.seeAlso, OWL.imports}:
                continue
            if self.kinds.get(p) in PROPERTIES:
                if p not in VALUE_PROPERTIES or self.kinds[s] != OWL.NamedIndividual:
                    self.error(s, "catalog", f"instance assertion {p} belongs outside the vocabulary")
                if self.kinds[p] == OWL.ObjectProperty and self.kinds.get(o) != OWL.NamedIndividual:
                    self.error(s, "range", f"expected a named individual for {p}, got {o}")
                continue
            if p == OWL.equivalentClass and s not in ENUMERATIONS and s != AWS.HostedRuntime:
                self.error(s, "unsupported", "unsupported equivalent class")
            if p not in AXIOMS.get(self.kinds[s], set()):
                self.error(s, "unsupported", f"unsupported predicate {p} for {self.kinds[s]}")

    def structure(self, term, node, predicates, rule):
        if not isinstance(node, BNode) or set(self.g.predicates(node)) != predicates:
            self.error(term, rule, "invalid anonymous expression or RDF list")
        if any(len(set(self.g.objects(node, p))) != 1 for p in predicates):
            self.error(term, rule, "expected one value per expression predicate")
        self.structures.add(node)

    def members(self, term, node, prop, rule):
        self.structure(term, node, {RDF.type, prop}, rule)
        kind = OWL.AllDifferent if prop == OWL.distinctMembers else OWL.Class
        if (node, RDF.type, kind) not in self.g:
            self.error(term, rule, f"expected {kind}")
        head = self.g.value(node, prop)
        values = set()
        while head != RDF.nil:
            self.structure(term, head, {RDF.first, RDF.rest}, rule)
            item = self.g.value(head, RDF.first)
            if item in values or not isinstance(item, URIRef):
                self.error(term, rule, f"repeated or invalid list member {item}")
            values.add(item)
            head = self.g.value(head, RDF.rest)
        return values

    def enumerations(self):
        for cls, required in ENUMERATIONS.items():
            actual = set(self.g.subjects(RDF.type, cls))
            if actual != required:
                self.error(cls, "enumeration", f"unexpected or missing values: {sorted(actual ^ required)}")
            equivalents = list(self.g.objects(cls, OWL.equivalentClass))
            if len(equivalents) != 1:
                self.error(cls, "enumeration", "expected exactly one equivalentClass enumeration")
            if self.members(cls, equivalents[0], OWL.oneOf, "enumeration") != required:
                self.error(cls, "enumeration", f"oneOf must contain exactly {sorted(required)}")

        expected = {RED.Level: set(LEVELS), TXING.Capability: set(self.g.subjects(RDF.type, TXING.Capability))}
        for node in self.g.subjects(RDF.type, OWL.AllDifferent):
            owner = RED.Level if self.owners[node] == "redcon.ttl" else TXING.Capability
            values = self.members(owner, node, OWL.distinctMembers, "distinct")
            if len(values) < 2 or values != expected.pop(owner, None):
                self.error(owner, "distinct", "AllDifferent must list all and only the declared values")
        for missing in expected:
            self.error(missing, "distinct", "missing AllDifferent declaration")

    def restrictions(self):
        remaining = RESTRICTIONS.copy()
        for relation in (RDFS.subClassOf, OWL.equivalentClass):
            for cls, expr in self.g.subject_objects(relation):
                if relation == OWL.equivalentClass and cls in ENUMERATIONS:
                    continue
                if isinstance(expr, URIRef) and relation == RDFS.subClassOf:
                    if self.kinds.get(expr) != OWL.Class:
                        self.error(cls, "reference", f"invalid superclass {expr}")
                    continue
                rule = "cardinality" if cls == CAP.Binding else "restriction"
                facets = set(self.g.predicates(expr)) & FACETS
                if len(facets) != 1 or (expr, RDF.type, OWL.Restriction) not in self.g:
                    self.error(cls, rule, "expected one supported OWL restriction")
                facet = facets.pop()
                self.structure(cls, expr, {RDF.type, OWL.onProperty, facet}, rule)
                prop = self.g.value(expr, OWL.onProperty)
                value = self.g.value(expr, facet)
                expected = remaining.pop((cls, relation, prop, facet), None)
                if expected is None:
                    supported = sorted({p for c, _, p, _ in RESTRICTIONS if c == cls})
                    self.error(cls, rule, f"unexpected or repeated {facet} on {prop}, supported properties: {supported}")
                if self.kinds.get(prop) != OWL.ObjectProperty or value != expected:
                    self.error(cls, rule, f"expected {facet} {expected} on object property {prop}, found {value}")
        for (cls, relation, prop, facet), value in remaining.items():
            rule = "cardinality" if cls == CAP.Binding else "restriction"
            self.error(cls, rule, f"missing {relation} restriction {facet} {value} on {prop}")

    def classes(self):
        g = self.g
        if (self.kinds.get(CAP.shadow) != OWL.ObjectProperty
                or (CAP.shadow, RDFS.domain, CAP.Binding) not in g
                or (CAP.shadow, RDFS.range, AWS.NamedShadow) not in g):
            fail("capability.ttl", "cardinality", CAP.shadow,
                 "expected an object property from capability:Binding to aws:NamedShadow")
        self.restrictions()
        if (AWS.IoTThing, RDFS.subClassOf, TXING.TechnicalRepresentation) not in g:
            self.error(AWS.IoTThing, "reference", "expected a subclass of txing:TechnicalRepresentation")
        for s, o in g.subject_objects(OWL.differentFrom):
            if s == o or self.kinds.get(o) != OWL.NamedIndividual:
                self.error(s, "distinct", f"differentFrom requires a different named individual, got {o}")
        for a, b in (
            (LIFECYCLE.device, LIFECYCLE.rig), (LIFECYCLE.reachable, LIFECYCLE.unavailable),
            (TXING.watchLink, TXING.actionLink), (TXING.Office, TXING.Witness),
            (CAP.indicator, CAP.badge), (CAP.executionEligibility, CAP.verifiedExecution),
        ):
            if (a, OWL.differentFrom, b) not in g and (b, OWL.differentFrom, a) not in g:
                self.error(a, "distinct", f"missing differentFrom {b}")
        pairs = set(g.subject_objects(OWL.disjointWith))
        for a, b in (
            (TXING.Txing, TXING.Rig), (TXING.Txing, TXING.TxingType),
            (TXING.RigType, TXING.TxingType), (TXING.TechnicalRepresentation, TXING.Txing),
            (TXING.TechnicalRepresentation, TXING.Rig), (TXING.CommandIntent, TXING.ReportedState),
            (TXING.Capability, CAP.Binding), (RED.Level, TXING.MessageType),
            (RED.Level, TXING.Availability),
        ):
            if (a, b) not in pairs and (b, a) not in pairs:
                self.error(a, "disjoint", f"missing disjointness with {b}")
        for a, b in pairs:
            if self.kinds.get(b) != OWL.Class:
                self.error(a, "disjoint", f"expected a class, got {b}")
        for term, kind in self.kinds.items():
            if kind not in {OWL.Class, OWL.NamedIndividual}:
                continue
            types = {term} if kind == OWL.Class else set(g.objects(term, RDF.type))
            ancestors = {t for cls in types for t in g.transitive_objects(cls, RDFS.subClassOf)}
            for a, b in pairs:
                if a in ancestors and b in ancestors:
                    self.error(term, "disjoint", f"simultaneously classified as {a} and {b}")

    def properties(self):
        g = self.g
        for prop, kind in self.kinds.items():
            if kind not in PROPERTIES or prop in EXTERNAL:
                continue
            for predicate in (RDFS.domain, RDFS.range):
                values = list(g.objects(prop, predicate))
                if predicate == RDFS.domain and prop == TXING.subject and not values:
                    continue
                if len(values) != 1:
                    self.error(prop, "reference", f"expected one {predicate}")
                value = values[0]
                expected = UNIONS.get((prop, predicate))
                if expected:
                    members = self.members(prop, value, OWL.unionOf, "union")
                    if members != expected:
                        self.error(prop, "union", f"expected {predicate} union of {sorted(expected)}")
                elif predicate == RDFS.range and kind == OWL.DatatypeProperty:
                    if value not in {XSD.integer, XSD.string, XSD.boolean}:
                        self.error(prop, "unsupported", f"unsupported datatype {value}")
                elif isinstance(value, BNode):
                    self.error(prop, "unsupported", f"unexpected anonymous {predicate}")
                elif self.kinds.get(value) != OWL.Class:
                    self.error(prop, "reference", f"expected class for {predicate}, got {value}")

            functional = (prop, RDF.type, OWL.FunctionalProperty) in g
            if prop in {RED.code, RED.fixedLevel, AWS.townAccount, LIFECYCLE.projectionCapability} and not functional:
                self.error(prop, "functional", "expected a functional property")
            inverse = (prop, RDF.type, OWL.InverseFunctionalProperty) in g
            if inverse != (prop in INVERSE_FUNCTIONAL):
                self.error(prop, "functional", f"expected inverse functionality = {prop in INVERSE_FUNCTIONAL}")
            if inverse:
                for obj in set(g.objects(None, prop)):
                    subjects = sorted(set(g.subjects(prop, obj)))
                    if len(subjects) > 1:
                        names = ", ".join(f"{s} ({self.owners[s]})" for s in subjects)
                        self.error(prop, "functional", f"multiple asserted owners of {obj}: {names}")
            for s in set(g.subjects(prop)):
                objects = set(g.objects(s, prop))
                if functional and len(objects) > 1:
                    self.error(s, "functional", f"multiple asserted values of {prop}")
                domain = g.value(prop, RDFS.domain)
                target = g.value(prop, RDFS.range)
                if (s, RDF.type, domain) not in g:
                    self.error(s, "domain", f"{prop} requires an explicit {domain} subject")
                for o in objects:
                    if kind == OWL.ObjectProperty:
                        valid = (o, RDF.type, target) in g
                    else:
                        valid = isinstance(o, Literal) and (o.datatype or XSD.string) == target and not o.ill_typed
                    if not valid:
                        self.error(s, "range", f"expected {target} as value of {prop}, got {o}")
