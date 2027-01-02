# Military readiness

**REDCON** stands for **readiness condition**. It gives towns, rigs and txings a common vocabulary for what each can do now. Lower numbers mean greater readiness.

A town and a rig can both be at **REDCON-1** while every txing on that rig is at **REDCON-4**. Each level describes one part of the system.

- **Town** — The current system assigns every town a fixed REDCON-1. This reflects the assumption that AWS is available. Check platform health and the readiness of individual rigs separately.
- **Rig** — At REDCON-1 the rig runs its full coordination workload, even when all its txings are asleep. At REDCON-4 it suspends that work but stays reachable for commands.
- **Txing** — The rig uses observed capabilities to determine the txing's readiness. Every txing supports REDCON-4. Higher levels depend on its type. A [weather station](https://github.com/mparkachov/txing/blob/main/devices/weather/manifest.toml) can spend its entire life at REDCON-4 sending small reports.

## Four live postures

The four levels and their ordering draw on [U.S. Army FM 71-1, Appendix E, Figure E-1](https://www.globalsecurity.org/military/library/policy/army/fm/71-1/711apxef.htm). The relationship is conceptual. txing defines its own capability requirements and makes no claim of formal military compliance.

| Level | Public name | Color | Meaning |
| --- | --- | --- | --- |
| REDCON-4 | Cold Camp | Green | **Minimum readiness.** The rig or txing stays reachable while its main work is suspended. |
| REDCON-3 | Torch-Up | Yellow | **Reduced readiness.** The action layer has power. Local control services may still be unavailable. |
| REDCON-2 | Ember Watch | Orange / Amber | **Operational readiness.** Local processing and control are available. Full remote interaction may still be unavailable. |
| REDCON-1 | Hot Rig | Red | **Full readiness.** A rig can perform its full coordination workload. A txing's action link and services are ready for live work. |

**REDCON carries no estimate or guarantee of time to readiness.** A txing may pass through REDCON-3 during startup or stay there indefinitely.

Hover over a REDCON level in Office to see its number, public name and color.

Each [capability badge](https://github.com/mparkachov/txing/blob/main/docs/components/office.md#capability-badges) has its own status dot. Green means available, yellow means a reported transition is in progress, and gray means inactive or unverified. A yellow dot can appear at any readiness level.

Hover over any badge to see its name and status. Screen readers announce the same text. Open the Session Log for Agent shutdown details.

Check [lifecycle availability](industry-standards.md#mqtt-and-sparkplug) before interpreting a level. After `NDEATH` for a rig or `DDEATH` for a txing, Office disables readiness commands for that rig or txing. It has **no live REDCON value** until the next birth.

## Requested, commandable and reported

- **Requested** is the target a caller issued.
- **Commandable** describes which targets the rig or txing type accepts.
- **Reported** is the posture the system can establish from evidence.

The virtual quad accepts requests for REDCON-1 and REDCON-4. It can report all four postures. A client that builds a command menu from observed levels would incorrectly offer two extra commands.

## When does a request converge?

For a live session, targets 1 through 3 accept equal or greater readiness. Sleep requires exactly 4. If the report or target is missing, convergence cannot be established.

| Requested | Reports that satisfy it |
| --- | --- |
| REDCON-1 | 1 |
| REDCON-2 | 1, 2 |
| REDCON-3 | 1, 2, 3 |
| REDCON-4 | 4 |

For example, a device can pass through REDCON-3 between samples. If the next report is REDCON-2, the request for 3 has succeeded. A later request to sleep still needs a report of 4.

On TBot and the virtual quad, the device can report sleep while its hosted agent is still shutting down. Office waits for [cloud shutdown evidence](distributed-ai.md#what-capabilityagent-tells-office) before highlighting REDCON-4. The virtual quad must also finish its simulator session. You can still wake the device while verification is pending.

## Comparing the `unit` and TBot device types

Both device types support all four REDCON levels. At every live level, the rig checks the [watch link](concept.md#watch-and-action-links) using the protocol for that device type.

- **`unit` over BLE** — An advertisement helps the rig find the device. The rig needs a GATT session in which it can read MCU state and expects command writes to work.
- **TBot over Thread** — Service discovery gives the rig an address. The rig needs a valid CoAP response from the MCU to establish reachability.

Once the rig confirms reachability, it reports **REDCON-4** while the board is off and **REDCON-3** when it has power but control is unavailable. **REDCON-2** requires a working board and control service. `unit` uses the Model Context Protocol (MCP) and TBot uses MAVLink. **REDCON-1** also requires [fresh evidence that the board can stream video](full-stack-coverage.md#3-observe-services).

## Technical references

| Link | Description |
| --- | --- |
| [REDCON graph](ontology/readiness.md) | Explore which reported levels satisfy each requested level. |
| [redcon.ttl](/ontology/redcon.ttl) | Turtle definitions of the four levels, their ordering, prerequisites and transitions. |
| [Operating posture](https://github.com/mparkachov/txing/blob/main/README.md#operating-posture) | Look up the public names, colors and meaning of each level. |
| [`unit` manifest](https://github.com/mparkachov/txing/blob/main/devices/unit/manifest.toml) | See how BLE, board power, MCP and video determine readiness on `unit`. |
| [TBot manifest](https://github.com/mparkachov/txing/blob/main/devices/tbot/manifest.toml) | Compare TBot's readiness rules for Thread, MAVLink and video. |
| [Virtual quad manifest](https://github.com/mparkachov/txing/blob/main/devices/virtual-quad/manifest.toml) | Compare two commandable levels with four reportable levels. |
| [Office target comparison](https://github.com/mparkachov/txing/blob/main/office/src/sparkplug-model.ts#L236-L247) | Read the TypeScript function that decides whether a request has succeeded. |
