# The txing architecture pattern

**Sleep cold → Wake on call → Action**

How do you keep a field device reachable when its main computer, camera and high-bandwidth radio are powered off?

**What** · A txing separates the small amount of work required to stay reachable from the work a caller wants the device to perform.

**Why** · A remote camera might stream for a minute a day. Keeping the video stack online for the other 1,439 minutes consumes power and bandwidth without delivering another frame.

**How** · Keep a watch link available, wake the action layer on demand and report readiness from observed capabilities. A caller can then distinguish “the board has power” from “the camera can stream.”

[Trace a wake request](full-stack-coverage.md){ .md-button .md-button--primary }
[Explore the txing graph](maps/txing.html){ .md-button }

## Six views of the architecture

<div class="grid cards" markdown>

-   :material-access-point-network: **[Concept](concept.md)**

    ---

    Decide what must stay awake. Separate watch and action links, then assign responsibility to the town, rig and txing.

-   :material-lan: **[Industry standards](industry-standards.md)**

    ---

    Map commands and reports onto MQTT, Sparkplug and AWS IoT. Identify who can publish a state change.

-   :material-target: **[Military readiness](military-readiness.md)**

    ---

    Derive REDCON from capabilities. Decide when a report satisfies a request and what happens on loss of contact.

-   :material-layers-triple-outline: **[Software stack](software-stack.md)**

    ---

    Locate each interface in the reference implementation, from Zephyr firmware to the Office client.

-   :material-chip: **[Distributed AI](distributed-ai.md)**

    ---

    Separate eligibility, execution and control authority. Decide where an operator process should run.

-   :material-transit-connection-variant: **[Full-stack coverage](full-stack-coverage.md)**

    ---

    Follow one camera wake-up from command to verified video readiness, then examine a stale report after shutdown.

</div>

## Using this guide

The **pattern** describes design choices you can apply to another system. The **reference implementation** shows how this repository applies them. The examples follow a camera on a device of type `unit`. The virtual quad illustrates a different readiness policy using the same vocabulary.

Each chapter links to an interactive graph. Select a node to read its definition. For machine-readable definitions, start with [txing.ttl](/ontology/txing.ttl) and follow its four imports. This vocabulary is advisory. The implementation contracts on GitHub govern current behavior.

[Project repository](https://github.com/mparkachov/txing) · [Engineering guides](https://github.com/mparkachov/txing/blob/main/docs/README.md) · [Turtle sources](https://github.com/mparkachov/txing/tree/main/ontology) · [txing.dev](/)
