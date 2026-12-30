# The txing architecture pattern

**Sleep cold → Wake on call → Action**

How do you keep a field device reachable when its main computer, camera and high-bandwidth radio are powered off?

**What** · A txing separates the small amount of work required to stay reachable from the work a caller wants the device to perform.

**Why** · A remote camera might stream for a minute a day. Keeping the video stack online for the other 1,439 minutes consumes power and bandwidth without delivering another frame.

**How** · Keep a watch link available, wake the action layer on demand and report readiness from observed capabilities. A caller can then distinguish “the board has power” from “the camera can stream.”

[From wake request to first frame](full-stack-coverage.md){ .md-button .md-button--primary }
[Explore the ontology](ontology/index.md){ .md-button }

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

    Follow a question from Office to the agent. Check when it can answer, see the camera or request control.

-   :material-transit-connection-variant: **[Full-stack coverage](full-stack-coverage.md)**

    ---

    Trace how Office, cloud services and field hardware work together to wake a device and deliver the first video frame.

</div>

## Using this guide

The **pattern** describes design choices you can apply to another system. The **reference implementation** shows how this repository applies them. Compare the [watch links](concept.md#watch-and-action-links) of two device types. `unit` uses BLE and TBot uses Thread. The virtual quad illustrates a different readiness policy using the same vocabulary.

Each chapter ends with **Technical references**. Open the interactive graph and select a node to read its definition. The ontology is advisory. The implementation contracts on GitHub govern current behavior.

## Technical references

| Link | Description |
| --- | --- |
| [txing.ttl](/ontology/txing.ttl) | Load the shared vocabulary and follow its four imports for the complete ontology. |
| [Turtle sources](https://github.com/mparkachov/txing/tree/main/ontology) | Browse the individual ontology modules and validation shapes on GitHub. |
| [Engineering guides](https://github.com/mparkachov/txing/blob/main/docs/README.md) | Find setup instructions, component guides and implementation contracts. |
| [Project repository](https://github.com/mparkachov/txing) | Explore the source code for the reference implementation. |
| [txing.dev](/) | Return to the project homepage for a summary of the six architecture topics. |
